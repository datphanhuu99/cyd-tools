package com.datphan.cydnav.nav

import com.datphan.cydnav.core.ble.LinkState
import com.datphan.cydnav.core.ble.Pt
import com.datphan.cydnav.feature.map.Scene
import com.datphan.cydnav.feature.route.Progress
import com.datphan.cydnav.feature.search.Place
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update

data class NavState(
    val running: Boolean = false,
    val link: LinkState = LinkState.OFF,
    val cydZoom: Int? = null,
    val ackAnchor: Int? = null,
    val destination: Place? = null,
    val progress: Progress? = null,
    val scene: Scene? = null,
    val route: List<Pt> = emptyList(),
    val pos: Pt? = null,
    val heading: Double = 0.0,
    val accuracy: Double? = null,
    val status: String? = null,
)

/** Trạng thái dùng chung giữa service (nguồn) và UI (chỉ đọc). */
object NavHub {
    private val _state = MutableStateFlow(NavState())
    val state: StateFlow<NavState> = _state

    internal fun update(f: (NavState) -> NavState) = _state.update(f)
}
