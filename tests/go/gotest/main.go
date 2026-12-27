// A static Go program (built without cgo) that asks for Ubuntu's paths the way real ones do. It
// prints one "key=value" line for each thing it tries; tests/scripts/test_go_programs.sh runs it,
// with Cortex's patch, on a root file system of its own and compares the lines.
package main

import (
	"fmt"
	"net"
	"net/http"
	"os"
	"os/exec"
	"os/user"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

func show(key string, v interface{}, err error) {
	if err != nil {
		fmt.Printf("%s=ERR %v\n", key, err)
		return
	}
	fmt.Printf("%s=%v\n", key, v)
}

func first(b []byte) string {
	s := string(b)
	if i := strings.IndexByte(s, '\n'); i >= 0 {
		s = s[:i]
	}
	return s
}

// stress reads many files from many goroutines at once, each of them its own, and checks every read
// returned the file that was asked for. The paths are rewritten into a scratch area: when two calls
// shared one, a thread that was not running for a moment found another path in it and Go programs
// (go build, go list) opened the wrong files.
func stress() {
	dir := "/tmp/gostress"
	os.RemoveAll(dir)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		fmt.Printf("stress=ERR %v\n", err)
		return
	}
	const files = 200
	for i := 0; i < files; i++ {
		name := fmt.Sprintf("%s/f%03d", dir, i)
		if err := os.WriteFile(name, []byte(fmt.Sprintf("file %03d\n", i)), 0o644); err != nil {
			fmt.Printf("stress=ERR %v\n", err)
			return
		}
	}
	const workers = 96
	const rounds = 300
	errs := make(chan string, workers)
	done := make(chan bool, workers)
	for w := 0; w < workers; w++ {
		go func(w int) {
			bad := 0
			first := ""
			for r := 0; r < rounds; r++ {
				i := (w*7 + r*13) % files
				name := fmt.Sprintf("%s/f%03d", dir, i)
				b, err := os.ReadFile(name)
				if err != nil || string(b) != fmt.Sprintf("file %03d\n", i) {
					bad++
					if first == "" {
						first = fmt.Sprintf("%s: read %q err=%v", name, b, err)
					}
				}
				if _, err := os.Stat(name); err != nil {
					bad++
					if first == "" {
						first = fmt.Sprintf("%s: stat err=%v", name, err)
					}
				}
			}
			if bad > 0 {
				errs <- fmt.Sprintf("worker %d: %d wrong, first: %s", w, bad, first)
			}
			done <- true
		}(w)
	}
	for w := 0; w < workers; w++ {
		<-done
	}
	close(errs)
	var wrong []string
	for e := range errs {
		wrong = append(wrong, e)
	}
	os.RemoveAll(dir)
	if len(wrong) > 0 {
		fmt.Printf("stress=WRONG %v\n", wrong[:1])
		return
	}
	fmt.Printf("stress=ok %d reads\n", workers*rounds)
}

// execstress starts a program from more goroutines at once than the patch has slots for (64). A
// program started by a vfork child keeps the slot its path was in until the goroutine that made the
// child makes its next call: when that was not given back, the goroutines after the sixty-fourth
// waited for a slot for good.
func execstress() {
	const workers = 80
	start := make(chan struct{})
	done := make(chan string, workers)
	for w := 0; w < workers; w++ {
		go func(w int) {
			<-start
			out, err := exec.Command("/usr/bin/hello", fmt.Sprint(w)).Output()
			if ee, ok := err.(*exec.ExitError); ok && ee.ExitCode() == 3 {
				err = nil // hello exits with 3
			}
			if err != nil || !strings.HasPrefix(string(out), "hello argc=2") {
				done <- fmt.Sprintf("worker %d: %q %v", w, out, err)
				return
			}
			done <- ""
		}(w)
	}
	close(start)
	var wrong []string
	timeout := time.After(100 * time.Second)
	for w := 0; w < workers; w++ {
		select {
		case e := <-done:
			if e != "" {
				wrong = append(wrong, e)
			}
		case <-timeout:
			fmt.Printf("execstress=HANG after %d of %d programs\n", w, workers)
			return
		}
	}
	if len(wrong) > 0 {
		fmt.Printf("execstress=WRONG %v\n", wrong[0])
		return
	}
	fmt.Printf("execstress=ok %d programs\n", workers)
}

func main() {
	if len(os.Args) > 1 && os.Args[1] == "execstress" {
		execstress()
		return
	}
	if len(os.Args) > 1 && os.Args[1] == "ubuntu" {
		ubuntu()
		return
	}
	if len(os.Args) > 1 && os.Args[1] == "ids" {
		ids()
		return
	}
	if len(os.Args) > 1 && os.Args[1] == "show-ids" {
		showIds("shown")
		return
	}
	if len(os.Args) > 1 && os.Args[1] == "stress" {
		stress()
		return
	}
	b, err := os.ReadFile("/etc/os-release")
	show("os-release", first(b), err)

	fi, err := os.Stat("/usr/bin/hello")
	if err == nil {
		show("stat-hello", fi.Mode().Perm()&0o100 != 0, nil)
	} else {
		show("stat-hello", nil, err)
	}

	entries, err := os.ReadDir("/")
	has := map[string]bool{}
	for _, e := range entries {
		has[e.Name()] = true
	}
	show("readdir-root", fmt.Sprintf("etc=%v usr=%v proc=%v", has["etc"], has["usr"], has["proc"]), err)

	_, err = os.Stat("/definitely/not/here")
	show("stat-missing", os.IsNotExist(err), nil)

	// A host path is left alone
	_, err = os.Stat("/proc/self/status")
	show("proc-status", err == nil, nil)

	// The pure Go resolver reads /etc/hosts
	addrs, err := net.LookupHost("fake.example")
	show("lookup-hosts", addrs, err)

	// Files made by the program are in the rootfs
	err = os.WriteFile("/tmp/go-wrote", []byte("data"), 0o600)
	show("write", err == nil, err)
	fi, err = os.Stat("/tmp/go-wrote")
	show("stat-written", fi != nil && fi.Size() == 4, err)
	show("glob", func() []string { m, _ := filepath.Glob("/tmp/go-w*"); return m }(), nil)
	err = os.Rename("/tmp/go-wrote", "/tmp/go-renamed")
	show("rename", err == nil, err)
	err = os.Remove("/tmp/go-renamed")
	show("remove", err == nil, err)
	err = os.MkdirAll("/tmp/go-dir/a/b", 0o755)
	show("mkdirall", err == nil, err)
	err = os.Symlink("/etc/os-release", "/tmp/go-dir/link")
	show("symlink", err == nil, err)
	target, err := os.Readlink("/tmp/go-dir/link")
	show("readlink", target, err)
	err = os.RemoveAll("/tmp/go-dir")
	show("removeall", err == nil, err)

	err = os.Chdir("/etc")
	show("chdir", err == nil, err)
	wd, err := os.Getwd()
	show("getwd", wd, err)

	// The Unix socket of a server is where the C library puts it
	_ = os.Remove("/tmp/go.sock")
	l, err := net.Listen("unix", "/tmp/go.sock")
	show("listen-unix", err == nil, err)
	if err == nil {
		go func() {
			c, e := l.Accept()
			if e == nil {
				c.Write([]byte("pong"))
				c.Close()
			}
		}()
		c, e := net.Dial("unix", "/tmp/go.sock")
		if e == nil {
			buf := make([]byte, 4)
			n, _ := c.Read(buf)
			show("dial-unix", string(buf[:n]), nil)
			c.Close()
		} else {
			show("dial-unix", nil, e)
		}
		l.Close()
		os.Remove("/tmp/go.sock")
	}

	exe, err := os.Executable()
	show("executable-is-absolute", filepath.IsAbs(exe), err)

	// Programs of the rootfs: by path, by name through PATH, with an argv[0] of their own, with an
	// environment of their own, in a directory of their own, and one that is not there
	run("exec-path", exec.Command("/usr/bin/hello", "one", "two words"))

	os.Setenv("PATH", "/usr/local/bin:/usr/bin:/bin")
	run("exec-lookpath", exec.Command("hello", "viapath"))

	cmd := exec.Command("/usr/bin/hello", "argv0")
	cmd.Args[0] = "renamed"
	run("exec-argv0", cmd)

	cmd = exec.Command("/usr/bin/hello", "ownenv")
	cmd.Env = []string{"HOME=/home/user"}
	run("exec-own-env", cmd)

	cmd = exec.Command("/usr/bin/hello")
	cmd.Dir = "/etc"
	run("exec-dir", cmd)

	run("exec-sh", exec.Command("/bin/sh", "-c", "echo from-sh; exit 4"))

	_, err = exec.Command("/usr/bin/not-a-program").Output()
	show("exec-missing", err != nil, nil)

	// Calls that Android lets no app make (it ends the program: SIGSYS) are answered instead (#132).
	// Linux would say EINVAL to the first and the last, and ENOENT to the second.
	mq := []byte("none\x00")
	_, _, e1 := syscall.Syscall(262, ^uintptr(0), 0, 0)                     // fanotify_init
	_, _, e2 := syscall.Syscall(181, uintptr(unsafe.Pointer(&mq[0])), 0, 0) // mq_unlink
	_, _, e3 := syscall.Syscall(194, 0, 0, 0)                               // shmget
	show("refused-calls", fmt.Sprintf("%d %d %d", int(e1), int(e2), int(e3)), nil)

	// A program of Android's is started as it is, without the hook in its environment
	if host := os.Getenv("GOTEST_HOST_PROGRAM"); host != "" {
		cmd = exec.Command(host)
		out, err := cmd.CombinedOutput()
		show("exec-host", fmt.Sprintf("%q", string(out)), err)
	}
}

func showIds(key string) {
	groups, err := os.Getgroups()
	show(key, fmt.Sprintf("%d %d %d %d %v", os.Getuid(), os.Geteuid(), os.Getgid(), os.Getegid(), groups), err)
}

func showOwner(key, name string) {
	fi, err := os.Lstat(name)
	if err != nil {
		show(key, nil, err)
		return
	}
	st := fi.Sys().(*syscall.Stat_t)
	open := "-"
	if f, err := os.Open(name); err == nil {
		if fi, err := f.Stat(); err == nil {
			o := fi.Sys().(*syscall.Stat_t)
			open = fmt.Sprintf("%d:%d", o.Uid, o.Gid)
		}
		f.Close()
	}
	show(key, fmt.Sprintf("%d:%d open %s", st.Uid, st.Gid, open), nil)
}

// Who the program is and who owns the files, which a static program asks the kernel (#126): root of
// the rootfs, not the app's Android user; and what it changes about that is so for it and for what it
// starts from then on
func ids() {
	showIds("start")
	if u, err := user.Current(); err != nil {
		show("user", nil, err)
	} else {
		show("user", u.Username+" "+u.HomeDir, nil)
	}
	showOwner("owner", "/etc/os-release")
	os.WriteFile("/home/user/go-owned", nil, 0o600)
	os.WriteFile("/tmp/go-owned", nil, 0o600)
	showOwner("owner-home", "/home/user/go-owned")
	os.Chdir("/home/user")
	showOwner("owner-home-relative", "go-owned")
	os.Chdir("/tmp")
	showOwner("owner-relative", "go-owned")
	show("chown", os.Chown("/tmp/go-owned", 33, 34), nil)
	showOwner("owner-chowned", "/tmp/go-owned")
	f, err := os.Open("go-owned")
	if err == nil {
		show("fchown", f.Chown(0, 7), nil)
		f.Close()
	}
	showOwner("owner-fchowned", "/tmp/go-owned")
	show("lchown-back", os.Lchown("/tmp/go-owned", 0, 0), nil)
	showOwner("owner-back", "/tmp/go-owned")
	show("chown-missing", os.Chown("/tmp/not-here", 1, 1) != nil, nil)

	// A program started as another user, by a child that shares this one's memory
	self, _ := os.Executable()
	cmd := exec.Command(self, "show-ids")
	cmd.SysProcAttr = &syscall.SysProcAttr{Credential: &syscall.Credential{Uid: 1000, Gid: 1000, Groups: []uint32{1000, 27}}}
	run("child", cmd)
	showIds("parent")
	run("child-plain", exec.Command(self, "show-ids"))
	cmd = exec.Command(self, "show-ids")
	cmd.Env = append(os.Environ(), "CORTEX_IDS=5,5,5:5,5,5")
	run("child-own-env", cmd)

	// The program itself: it cannot go back, its files are its user's, and so are its programs
	show("setgroups", syscall.Setgroups([]int{1000, 27, 5}), nil)
	show("setgid", syscall.Setgid(1000), nil)
	show("setuid", syscall.Setuid(1000), nil)
	showIds("changed")
	show("setuid-back", syscall.Setuid(0), nil)
	os.WriteFile("/tmp/go-user", nil, 0o600)
	showOwner("owner-user", "/tmp/go-user")
	os.Mkdir("/tmp/go-user-dir", 0o700)
	showOwner("owner-user-dir", "/tmp/go-user-dir")
	show("chown-others", os.Chown("/etc/os-release", 1000, 1000) != nil, nil)
	show("chgrp-own", os.Chown("/tmp/go-user", -1, 27), nil)
	showOwner("owner-chgrp", "/tmp/go-user")
	run("child-of-changed", exec.Command(self, "show-ids"))
	// The record of a file goes with it: a new one of that name is made by the same user again
	for _, n := range []string{"/tmp/go-user", "/tmp/go-user-dir", "/tmp/go-owned", "/home/user/go-owned"} {
		os.Remove(n)
	}
}

// What a real Ubuntu root file system answers (the emulator test, tests/e2e/in-terminal.sh):
// the things Go programs of every kind do first
func ubuntu() {
	b, err := os.ReadFile("/etc/os-release")
	show("os-release", first(b), err)
	b, err = os.ReadFile("/etc/passwd")
	show("passwd-root", strings.HasPrefix(string(b), "root:"), err)
	b, err = os.ReadFile("/etc/resolv.conf")
	show("resolv-conf", strings.Contains(string(b), "nameserver"), err)
	_, err = os.Stat("/usr/bin/bash")
	show("stat-bash", err == nil, err)
	_, err = os.Stat("/usr/share/zoneinfo/UTC")
	show("stat-zoneinfo", err == nil, err)
	os.Chdir("/etc")
	wd, err := os.Getwd()
	show("getwd", wd, err)
	run("exec-uname", exec.Command("uname", "-m"))
	run("exec-env", exec.Command("/usr/bin/env", "echo", "hi"))
	run("exec-sh", exec.Command("/bin/sh", "-c", "echo $0; exit 3"))
	cmd := exec.Command("/usr/bin/env", "sh", "-c", "echo $0")
	cmd.Args[0] = "named"
	run("exec-argv0", cmd)
	// The name server of resolv.conf, and certificates, as Android's network has them
	addrs, err := net.LookupHost("archive.ubuntu.com")
	show("dns", len(addrs) > 0, err)
	client := &http.Client{Timeout: 30 * time.Second}
	resp, err := client.Get("https://archive.ubuntu.com/ubuntu/dists/resolute/InRelease")
	if err == nil {
		resp.Body.Close()
		show("https", resp.StatusCode, nil)
	} else {
		show("https", nil, err)
	}
}

func run(key string, cmd *exec.Cmd) {
	out, err := cmd.Output()
	code := 0
	if ee, ok := err.(*exec.ExitError); ok {
		code = ee.ExitCode()
		err = nil
	}
	if err != nil {
		fmt.Printf("%s=ERR %v\n", key, err)
		return
	}
	fmt.Printf("%s=%s exit=%d\n", key, strings.TrimSpace(string(out)), code)
}
