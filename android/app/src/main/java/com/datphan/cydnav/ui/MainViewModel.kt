package com.datphan.cydnav.ui

import android.app.Application
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.datphan.cydnav.feature.search.Nominatim
import com.datphan.cydnav.feature.search.Place
import com.datphan.cydnav.nav.NavHub
import com.datphan.cydnav.nav.NavService
import com.datphan.cydnav.nav.NavState
import com.datphan.cydnav.nav.Settings
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.FlowPreview
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.debounce
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

data class SearchUi(
    val query: String = "",
    val results: List<Place> = emptyList(),
    val loading: Boolean = false,
    val error: String? = null,
    val recent: List<Place> = emptyList(),
    val osrmUrl: String = Settings.DEFAULT_OSRM,
    val profile: String = "driving",
    val theme: Int = 0,
)

@OptIn(FlowPreview::class)
class MainViewModel(
    app: Application,
) : AndroidViewModel(app) {
    private val settings = Settings(app)
    private val nominatim = Nominatim()
    private val query = MutableStateFlow("")
    private val _ui =
        MutableStateFlow(
            SearchUi(recent = settings.recent, osrmUrl = settings.osrmUrl, profile = settings.profile, theme = settings.theme),
        )
    val ui: StateFlow<SearchUi> = _ui.asStateFlow()
    val nav: StateFlow<NavState> = NavHub.state

    init {
        viewModelScope.launch {
            query.debounce(800).distinctUntilChanged().collect { q -> search(q) }
        }
    }

    fun onQuery(q: String) {
        _ui.update { it.copy(query = q) }
        query.value = q
    }

    private suspend fun search(q: String) {
        if (q.trim().length < 3 || Nominatim.parseCoords(q) != null) {
            _ui.update { it.copy(results = emptyList(), loading = false, error = null) }
            return
        }
        _ui.update { it.copy(loading = true, error = null) }
        val r = runCatching { withContext(Dispatchers.IO) { nominatim.search(q) } }
        _ui.update { it.copy(loading = false, results = r.getOrDefault(emptyList()), error = r.exceptionOrNull()?.message) }
    }

    fun coordsPlace(): Place? = Nominatim.parseCoords(_ui.value.query)?.let { Place("%.6f, %.6f".format(it.lat, it.lon), it) }

    fun navigate(p: Place) {
        settings.addRecent(p)
        _ui.update { it.copy(recent = settings.recent, results = emptyList()) }
        NavService.navigate(getApplication(), p)
    }

    fun stopNavigation() = NavService.navigate(getApplication(), null)

    fun connect() = NavService.start(getApplication())

    fun stopAll() = NavService.stop(getApplication())

    fun setOsrm(url: String) {
        settings.osrmUrl = url
        _ui.update { it.copy(osrmUrl = settings.osrmUrl) }
    }

    fun setProfile(p: String) {
        settings.profile = p
        _ui.update { it.copy(profile = p) }
    }

    fun setTheme(t: Int) {
        settings.theme = t
        _ui.update { it.copy(theme = t) }
    }
}
