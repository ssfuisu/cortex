package org.cortex.terminal

import android.content.res.ColorStateList
import android.graphics.drawable.ColorDrawable
import android.util.TypedValue
import android.view.View
import android.widget.TextView
import androidx.core.content.res.ResourcesCompat
import androidx.appcompat.widget.SwitchCompat
import androidx.preference.PreferenceFragmentCompat
import androidx.recyclerview.widget.RecyclerView
import org.cortex.terminal.view.Chrome

/**
 * The settings list in the colors of the terminal's scheme. The list is Android's own, whose texts
 * are light (the theme of the screen is a dark one) and whose accent is one fixed blue: on a light
 * scheme the texts could not be read, and on any other scheme the headings and the switches were of
 * another color than the rest of the app. The rows are colored when they come on screen; the
 * preferences, their keys and what they do are the library's as before.
 */
internal class SettingsStyle(private val fragment: PreferenceFragmentCompat) {

    fun install() {
        val p = Chrome.palette
        // Every row starts at the page's margin, as the headings do (no room kept for icons)
        fun noIcons(group: androidx.preference.PreferenceGroup) {
            for (i in 0 until group.preferenceCount) {
                val pref = group.getPreference(i)
                pref.isIconSpaceReserved = false
                if (pref is androidx.preference.PreferenceGroup) noIcons(pref)
            }
        }
        fragment.preferenceScreen?.let { noIcons(it) }
        fragment.setDivider(ColorDrawable(p.outline))
        fragment.setDividerHeight(1)
        fragment.listView.addOnChildAttachStateChangeListener(object : RecyclerView.OnChildAttachStateChangeListener {
            override fun onChildViewAttachedToWindow(view: View) = style(view)
            override fun onChildViewDetachedFromWindow(view: View) {}
        })
    }

    /** A color that is dimmer when the row is off (a setting that depends on another one that is off). */
    private fun forState(color: Int): ColorStateList = ColorStateList(
        arrayOf(intArrayOf(-android.R.attr.state_enabled), intArrayOf()),
        intArrayOf(Chrome.withAlpha(color, 110), color)
    )

    private val medium by lazy { ResourcesCompat.getFont(fragment.requireContext(), R.font.instrument_sans_medium) }
    private val semibold by lazy { ResourcesCompat.getFont(fragment.requireContext(), R.font.instrument_sans_semibold) }

    private fun style(view: View) {
        val p = Chrome.palette
        val density = view.resources.displayMetrics.density
        val margin = (20 * density).toInt()
        view.setPaddingRelative(margin, view.paddingTop, margin, view.paddingBottom)
        val title = view.findViewById<TextView>(android.R.id.title)
        val summary = view.findViewById<TextView>(android.R.id.summary)
        val switch = view.findViewById<View>(androidx.preference.R.id.switchWidget) as? SwitchCompat
        // A heading is the one row with no widget frame (its layout has a summary too): small
        // capitals, quiet
        if (summary == null || view.findViewById<View>(android.R.id.widget_frame) == null) {
            title?.apply {
                setTextColor(p.textDim)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
                isAllCaps = true
                letterSpacing = 0.07f
                typeface = semibold
            }
            return
        }
        title?.apply {
            setTextColor(forState(p.text))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f)
            typeface = medium
        }
        summary.setTextColor(forState(p.textDim))
        summary.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
        if (switch != null) {
            val checked = intArrayOf(android.R.attr.state_checked)
            switch.thumbTintList = ColorStateList(arrayOf(checked, intArrayOf()), intArrayOf(p.accent, p.textFaint))
            switch.trackTintList = ColorStateList(
                arrayOf(checked, intArrayOf()),
                intArrayOf(Chrome.withAlpha(p.accent, 100), p.raisedHigh)
            )
        }
    }
}
