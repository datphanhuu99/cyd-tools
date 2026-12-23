package com.datphan.cydnav.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.datphan.cydnav.R
import com.datphan.cydnav.core.ble.LinkState
import com.datphan.cydnav.feature.search.Nominatim
import com.datphan.cydnav.feature.search.Place
import com.datphan.cydnav.nav.NavState
import java.util.Locale

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun MainScreen(
    ui: SearchUi,
    nav: NavState,
    onQuery: (String) -> Unit,
    onPick: (Place) -> Unit,
    onUseCoords: () -> Unit,
    onConnect: () -> Unit,
    onStopAll: () -> Unit,
    onStopNav: () -> Unit,
    onOsrm: (String) -> Unit,
    onProfile: (String) -> Unit,
    onTheme: (Int) -> Unit,
) {
    Scaffold(topBar = { TopAppBar(title = { Text(stringResource(R.string.app_name)) }) }) { pad ->
        LazyColumn(
            contentPadding =
                PaddingValues(
                    start = 16.dp,
                    end = 16.dp,
                    top = pad.calculateTopPadding() + 8.dp,
                    bottom =
                        pad.calculateBottomPadding() + 16.dp,
                ),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            item { StatusCard(nav, onConnect, onStopAll) }
            nav.destination?.let { d -> item { NavCard(d, nav, onStopNav) } }
            item {
                Section(stringResource(R.string.preview)) {
                    ScenePreview(nav.scene, nav.route, nav.pos, nav.heading, nav.cydZoom ?: 200)
                    val sc = nav.scene
                    Text(
                        if (sc == null) {
                            stringResource(R.string.no_map)
                        } else {
                            stringResource(
                                R.string.map_info,
                                sc.anchorId,
                                sc.radius,
                                sc.ways.size,
                                sc.ways.sumOf { it.pts.size },
                                nav.route.size,
                            )
                        },
                        style = MaterialTheme.typography.bodySmall,
                    )
                }
            }
            item { SearchCard(ui, onQuery, onUseCoords) }
            items(ui.results) { PlaceRow(it, onPick) }
            if (ui.results.isEmpty() && ui.recent.isNotEmpty()) {
                item { Text(stringResource(R.string.recent), style = MaterialTheme.typography.titleSmall) }
                items(ui.recent) { PlaceRow(it, onPick) }
            }
            item { SettingsCard(ui, onOsrm, onProfile, onTheme) }
            item {
                Text(
                    stringResource(R.string.attribution),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        }
    }
}

@Composable
private fun Section(
    title: String,
    content: @Composable () -> Unit,
) {
    Card(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(title, style = MaterialTheme.typography.titleMedium)
            content()
        }
    }
}

@Composable
private fun StatusCard(
    nav: NavState,
    onConnect: () -> Unit,
    onStopAll: () -> Unit,
) {
    Section(stringResource(R.string.connection)) {
        val link =
            when (nav.link) {
                LinkState.OFF -> R.string.link_off
                LinkState.SCANNING -> R.string.link_scanning
                LinkState.CONNECTING -> R.string.link_connecting
                LinkState.READY -> R.string.link_ready
            }
        Text(stringResource(link), style = MaterialTheme.typography.bodyLarge)
        Text(
            stringResource(
                R.string.status_line,
                nav.cydZoom?.let { "$it m" } ?: "–",
                nav.accuracy?.let { "±${it.toInt()} m" } ?: "–",
                nav.ackAnchor?.toString() ?: "–",
            ),
            style = MaterialTheme.typography.bodyMedium,
        )
        nav.status?.let { Text(it, color = MaterialTheme.colorScheme.onSurfaceVariant) }
        if (nav.running) {
            OutlinedButton(onClick = onStopAll) { Text(stringResource(R.string.stop)) }
        } else {
            Button(onClick = onConnect) { Text(stringResource(R.string.connect)) }
        }
    }
}

private val kindText =
    intArrayOf(
        R.string.k_straight,
        R.string.k_slight_left,
        R.string.k_left,
        R.string.k_sharp_left,
        R.string.k_slight_right,
        R.string.k_right,
        R.string.k_sharp_right,
        R.string.k_uturn,
        R.string.k_roundabout,
        R.string.k_merge,
        R.string.k_arrive,
        R.string.k_depart,
    )

@Composable
private fun NavCard(
    dest: Place,
    nav: NavState,
    onStopNav: () -> Unit,
) {
    Section(stringResource(R.string.navigating)) {
        Text(dest.name, maxLines = 2, overflow = TextOverflow.Ellipsis)
        val pr = nav.progress
        if (pr == null) {
            LinearProgressIndicator(Modifier.fillMaxWidth())
        } else {
            Text(
                stringResource(kindText.getOrElse(pr.kind) { R.string.k_straight }) + " · " + fmtDist(pr.distToManeuver),
                style = MaterialTheme.typography.headlineSmall,
            )
            if (pr.name.isNotEmpty()) Text(pr.name)
            Text(
                stringResource(R.string.remain, fmtDist(pr.remain), (pr.eta / 60).toInt(), pr.offRoute.toInt()),
                style = MaterialTheme.typography.bodySmall,
            )
        }
        OutlinedButton(onClick = onStopNav) { Text(stringResource(R.string.stop_nav)) }
    }
}

private fun fmtDist(m: Double) = if (m >= 1000) String.format(Locale.US, "%.1f km", m / 1000) else "${m.toInt()} m"

@Composable
private fun SearchCard(
    ui: SearchUi,
    onQuery: (String) -> Unit,
    onUseCoords: () -> Unit,
) {
    Section(stringResource(R.string.destination)) {
        OutlinedTextField(
            value = ui.query,
            onValueChange = onQuery,
            modifier = Modifier.fillMaxWidth(),
            singleLine = true,
            label = { Text(stringResource(R.string.search_hint)) },
        )
        if (ui.loading) LinearProgressIndicator(Modifier.fillMaxWidth())
        ui.error?.let { Text(stringResource(R.string.search_error, it), color = MaterialTheme.colorScheme.error) }
        if (Nominatim.parseCoords(ui.query) != null) {
            Button(onClick = onUseCoords) { Text(stringResource(R.string.use_coords)) }
        }
    }
}

@Composable
private fun PlaceRow(
    p: Place,
    onPick: (Place) -> Unit,
) {
    Column(Modifier.fillMaxWidth().clickable { onPick(p) }.padding(vertical = 12.dp, horizontal = 4.dp)) {
        Text(p.name, maxLines = 2, overflow = TextOverflow.Ellipsis)
        Text(String.format(Locale.US, "%.5f, %.5f", p.pos.lat, p.pos.lon), style = MaterialTheme.typography.bodySmall)
    }
    HorizontalDivider()
}

@Composable
private fun SettingsCard(
    ui: SearchUi,
    onOsrm: (String) -> Unit,
    onProfile: (String) -> Unit,
    onTheme: (Int) -> Unit,
) {
    Section(stringResource(R.string.settings)) {
        var url by remember(ui.osrmUrl) { mutableStateOf(ui.osrmUrl) }
        OutlinedTextField(
            value = url,
            onValueChange = { url = it },
            modifier = Modifier.fillMaxWidth(),
            singleLine = true,
            label = { Text(stringResource(R.string.osrm_url)) },
        )
        if (url != ui.osrmUrl) OutlinedButton(onClick = { onOsrm(url) }) { Text(stringResource(R.string.save)) }
        Text(stringResource(R.string.profile), style = MaterialTheme.typography.labelLarge)
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            listOf("driving" to R.string.p_driving, "cycling" to R.string.p_cycling, "foot" to R.string.p_foot).forEach { (k, l) ->
                FilterChip(selected = ui.profile == k, onClick = { onProfile(k) }, label = { Text(stringResource(l)) })
            }
        }
        Text(stringResource(R.string.profile_note), style = MaterialTheme.typography.bodySmall)
        Text(stringResource(R.string.theme), style = MaterialTheme.typography.labelLarge)
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            listOf(R.string.t_system, R.string.t_light, R.string.t_dark).forEachIndexed { i, l ->
                FilterChip(selected = ui.theme == i, onClick = { onTheme(i) }, label = { Text(stringResource(l)) })
            }
        }
    }
}
