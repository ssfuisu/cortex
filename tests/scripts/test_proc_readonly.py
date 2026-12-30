# Run with python3 inside Cortex with the hook loaded.
import ctypes, errno, fcntl, os
lib = ctypes.CDLL(None, use_errno=True)
for path in ('/proc/self/status', '/proc/self/auxv', f'/proc/{os.getpid()}/status'):
    for flags in (0, os.O_CLOEXEC):
        fd = lib.open(path.encode(), flags | os.O_RDONLY)
        assert fd >= 0, (path, ctypes.get_errno())
        try:
            assert fcntl.fcntl(fd, fcntl.F_GETFL) & os.O_ACCMODE == os.O_RDONLY, path
            assert os.get_inheritable(fd) == (flags == 0), path
            data = os.read(fd, 8192)
            assert data and os.pread(fd, len(data), 0) == data
            if path.endswith('status'):
                assert b'Uid:' in data
            try:
                os.write(fd, b'x')
            except OSError as e:
                assert e.errno == errno.EBADF
            else:
                raise AssertionError('writable proc descriptor')
        finally:
            os.close(fd)
    print(path, 'OK')
