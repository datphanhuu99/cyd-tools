package com.datphan.cydnav.ui

import android.Manifest
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.runtime.getValue
import androidx.core.content.ContextCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle

class MainActivity : ComponentActivity() {
    private val vm: MainViewModel by viewModels()
    private var pending: (() -> Unit)? = null

    private val permLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { res ->
            val needed = required()
            if (needed.all { res[it] == true || granted(it) }) pending?.invoke()
            pending = null
        }

    /** Quyền bắt buộc: vị trí chính xác; BLE mới (31+) hoặc vị trí cho BLE cũ (≤30); thông báo (33+). */
    private fun required(): List<String> =
        buildList {
            add(Manifest.permission.ACCESS_FINE_LOCATION)
            if (Build.VERSION.SDK_INT >= 31) {
                add(Manifest.permission.BLUETOOTH_SCAN)
                add(Manifest.permission.BLUETOOTH_CONNECT)
            }
        }

    private fun granted(p: String) = ContextCompat.checkSelfPermission(this, p) == PackageManager.PERMISSION_GRANTED

    private fun withPermissions(action: () -> Unit) {
        val ask = required().toMutableList()
        if (Build.VERSION.SDK_INT >= 33) ask += Manifest.permission.POST_NOTIFICATIONS
        val missing = ask.filterNot(::granted)
        if (missing.isEmpty()) {
            action()
        } else {
            pending = action
            permLauncher.launch(missing.toTypedArray())
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            val ui by vm.ui.collectAsStateWithLifecycle()
            val nav by vm.nav.collectAsStateWithLifecycle()
            CydNavTheme(ui.theme) {
                MainScreen(
                    ui = ui,
                    nav = nav,
                    onQuery = vm::onQuery,
                    onPick = { p -> withPermissions { vm.navigate(p) } },
                    onUseCoords = { vm.coordsPlace()?.let { p -> withPermissions { vm.navigate(p) } } },
                    onConnect = { withPermissions { vm.connect() } },
                    onStopAll = vm::stopAll,
                    onStopNav = vm::stopNavigation,
                    onOsrm = vm::setOsrm,
                    onProfile = vm::setProfile,
                    onTheme = vm::setTheme,
                )
            }
        }
    }
}
