package org.cortex.terminal.session

import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import androidx.recyclerview.widget.RecyclerView
import org.cortex.terminal.R
import org.cortex.terminal.databinding.ItemSessionBinding
import org.cortex.terminal.view.Chrome

class SessionAdapter(
    private val sessionManager: SessionManager,
    private val onSelect: (Int) -> Unit,
    private val onClose: (Int) -> Unit,
    private val onRename: ((Int) -> Unit)? = null
) : RecyclerView.Adapter<SessionAdapter.ViewHolder>() {

    class ViewHolder(val binding: ItemSessionBinding) : RecyclerView.ViewHolder(binding.root)

    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): ViewHolder {
        val binding = ItemSessionBinding.inflate(LayoutInflater.from(parent.context), parent, false)
        return ViewHolder(binding)
    }

    override fun onBindViewHolder(holder: ViewHolder, position: Int) {
        val isActive = position == sessionManager.currentSessionIndex
        val binding = holder.binding
        val context = holder.itemView.context
        val density = context.resources.displayMetrics.density
        val p = Chrome.palette

        val session = synchronized(sessionManager.sessions) { sessionManager.sessions.getOrNull(position) }
        binding.sessionLabelText.text = session?.customName ?: context.getString(R.string.session_label, position + 1)

        // The session on screen is a card a little lighter than the drawer, with the accent's dot;
        // the others sit flat on the drawer with a quiet dot
        val radius = 12 * density
        binding.sessionItemRoot.background = Chrome.ripple(
            Chrome.rounded(if (isActive) p.raised else 0, radius),
            Chrome.withAlpha(p.accent, 50),
            radius
        )
        binding.sessionDot.background = Chrome.rounded(if (isActive) p.accent else p.textFaint, 3 * density)
        binding.sessionLabelText.setTextColor(p.text)

        binding.btnSessionClose.visibility = View.VISIBLE
        binding.btnSessionClose.setTextColor(p.textDim)
        binding.btnSessionClose.background = Chrome.ripple(Chrome.rounded(0, 18 * density), Chrome.withAlpha(p.danger, 70), 18 * density)
        binding.btnSessionClose.setOnClickListener {
            val pos = holder.bindingAdapterPosition
            if (pos != RecyclerView.NO_POSITION) {
                onClose(pos)
            }
        }

        binding.sessionItemRoot.setOnLongClickListener {
            val pos = holder.bindingAdapterPosition
            val rename = onRename
            if (pos == RecyclerView.NO_POSITION || rename == null) return@setOnLongClickListener false
            it.performHapticFeedback(android.view.HapticFeedbackConstants.LONG_PRESS)
            rename(pos)
            true
        }

        binding.sessionItemRoot.setOnClickListener {
            val pos = holder.bindingAdapterPosition
            if (pos != RecyclerView.NO_POSITION) {
                onSelect(pos)
            }
        }
    }

    override fun getItemCount(): Int = sessionManager.sessions.size
}
