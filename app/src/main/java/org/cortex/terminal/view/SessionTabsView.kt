package org.cortex.terminal.view

import android.content.Context
import android.graphics.Typeface
import android.util.AttributeSet
import android.util.TypedValue
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.View
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.TextView
import org.cortex.terminal.R

/**
 * The strip above the terminal with one tab for each session, in the colors of the terminal: each tab
 * is a small chip with a dot and the session's number (or name); the session being shown is the lighter
 * chip, with the accent's dot and a close button. A button at the end starts a new session. It
 * scrolls sideways when the tabs do not fit.
 */
class SessionTabsView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
    defStyleAttr: Int = 0
) : LinearLayout(context, attrs, defStyleAttr) {

    /**
     * [title] is what a screen reader says ("Session 2"); the tab itself shows the number, or the
     * [name] the user gave the session.
     */
    class Tab(val title: String, val name: String? = null)

    var onSelect: ((Int) -> Unit)? = null
    /** A long press on a tab: rename its session */
    var onRename: ((Int) -> Unit)? = null
    var onClose: ((Int) -> Unit)? = null
    var onNew: (() -> Unit)? = null

    private val density = resources.displayMetrics.density
    private val scroll = HorizontalScrollView(context)
    private val strip = LinearLayout(context)
    private val newButton = TextView(context)
    private var tabs: List<Tab> = emptyList()
    private var active = -1

    private fun dp(v: Int): Int = (v * density + 0.5f).toInt()

    /** The terminal's monospace font, for the numbers of the tabs. */
    private val mono: Typeface by lazy {
        try { Typeface.createFromAsset(context.assets, "fonts/JetBrainsMono.ttf") } catch (e: Exception) { Typeface.MONOSPACE }
    }

    init {
        orientation = HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL

        scroll.isHorizontalScrollBarEnabled = false
        scroll.overScrollMode = OVER_SCROLL_NEVER
        strip.orientation = HORIZONTAL
        strip.gravity = Gravity.CENTER_VERTICAL
        strip.setPadding(dp(12), 0, dp(2), 0)
        scroll.addView(strip, android.widget.FrameLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.MATCH_PARENT))
        addView(scroll, LayoutParams(0, LayoutParams.MATCH_PARENT, 1f))

        newButton.text = "+"
        newButton.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22f)
        newButton.includeFontPadding = false
        newButton.gravity = Gravity.CENTER
        newButton.contentDescription = context.getString(R.string.drawer_new_session)
        newButton.setOnClickListener {
            it.performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK)
            onNew?.invoke()
        }
        addView(newButton, LayoutParams(dp(32), dp(32)).apply { marginEnd = dp(8); marginStart = dp(4) })
        applyPalette()
    }

    /** Shows these tabs, the one at [activeIndex] being the session on screen. */
    fun update(newTabs: List<Tab>, activeIndex: Int) {
        val unchanged = activeIndex == active && newTabs.size == tabs.size &&
            newTabs.indices.all { newTabs[it].title == tabs[it].title && newTabs[it].name == tabs[it].name }
        tabs = newTabs
        val activeChanged = activeIndex != active
        active = activeIndex
        if (unchanged) return
        rebuild()
        if (activeChanged) scrollToActive()
    }

    /** Draws the tabs again in the colors of the scheme now in use. */
    fun applyPalette() {
        val p = Chrome.palette
        setBackgroundColor(p.bar)
        newButton.setTextColor(p.textDim)
        newButton.background = Chrome.ripple(Chrome.rounded(0, dp(16).toFloat()), Chrome.withAlpha(p.accent, 60), dp(16).toFloat())
        rebuild()
    }

    private fun scrollToActive() {
        strip.post {
            val v = strip.getChildAt(active) ?: return@post
            scroll.smoothScrollTo(maxOf(0, v.left - dp(28)), 0)
        }
    }

    private fun rebuild() {
        strip.removeAllViews()
        for ((index, tab) in tabs.withIndex()) {
            strip.addView(tabView(index, tab, index == active))
        }
    }

    private fun text(label: String, sp: Float, color: Int, bold: Boolean): TextView =
        TextView(context).apply {
            text = label
            setTextSize(TypedValue.COMPLEX_UNIT_SP, sp)
            setTextColor(color)
            typeface = if (bold) mono else Typeface.DEFAULT
            includeFontPadding = false
            gravity = Gravity.CENTER_VERTICAL
        }

    private fun tabView(index: Int, tab: Tab, isActive: Boolean): View {
        val p = Chrome.palette
        val radius = dp(6).toFloat()
        val row = LinearLayout(context).apply {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), 0, dp(if (isActive) 2 else 10), 0)
            background = Chrome.ripple(
                Chrome.rounded(if (isActive) p.raised else 0, radius),
                Chrome.withAlpha(p.accent, 50),
                radius
            )
            isClickable = true
            isFocusable = true
            contentDescription = tab.title
            setOnClickListener {
                if (index != active) it.performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK)
                onSelect?.invoke(index)
            }
            setOnLongClickListener {
                val listener = onRename ?: return@setOnLongClickListener false
                it.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
                listener(index)
                true
            }
        }
        // A dot: the accent for the session on screen
        row.addView(View(context).apply {
            background = Chrome.rounded(if (isActive) p.accent else p.textFaint, dp(3).toFloat())
        }, LayoutParams(dp(6), dp(6)).apply { marginEnd = dp(7) })
        // The number of the session, or the name the user gave it
        val label = tab.name ?: (index + 1).toString()
        row.addView(text(label, 12f, if (isActive) p.text else p.textDim, true).apply {
            if (tab.name != null) {
                maxWidth = dp(150)
                maxLines = 1
                ellipsize = android.text.TextUtils.TruncateAt.END
            }
        })
        if (isActive) {
            val close = text("✕", 11f, p.textDim, false).apply {
                gravity = Gravity.CENTER
                contentDescription = context.getString(R.string.close_session)
                setOnClickListener {
                    it.performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK)
                    onClose?.invoke(index)
                }
                background = Chrome.ripple(Chrome.rounded(0, dp(11).toFloat()), Chrome.withAlpha(p.danger, 70), dp(11).toFloat())
            }
            row.addView(close, LayoutParams(dp(24), dp(24)).apply { marginStart = dp(4) })
        }
        row.layoutParams = LayoutParams(LayoutParams.WRAP_CONTENT, dp(28)).apply {
            marginEnd = dp(4)
        }
        return row
    }
}
