package com.datphan.cydnav.nav

import android.annotation.SuppressLint
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Build
import android.os.Bundle
import android.os.IBinder
import android.os.Looper
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat
import com.datphan.cydnav.R
import com.datphan.cydnav.core.ble.BleLink
import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.feature.search.Place
import com.datphan.cydnav.ui.MainActivity
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel

/** Foreground service (location + connectedDevice) để chạy khi tắt màn hình. */
class NavService :
    Service(),
    LocationListener {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private lateinit var link: BleLink
    private lateinit var engine: NavEngine

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        link = BleLink(this, scope)
        engine = NavEngine(scope, link, Settings(this))
    }

    @SuppressLint("MissingPermission")
    override fun onStartCommand(
        intent: Intent?,
        flags: Int,
        startId: Int,
    ): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopSelf()
                return START_NOT_STICKY
            }

            ACTION_DEST -> {
                val name = intent.getStringExtra(EXTRA_NAME)
                val dest =
                    if (name ==
                        null
                    ) {
                        null
                    } else {
                        Place(name, LatLon(intent.getDoubleExtra(EXTRA_LAT, 0.0), intent.getDoubleExtra(EXTRA_LON, 0.0)))
                    }
                if (NavHub.state.value.running) {
                    engine.setDestination(dest)
                    return START_NOT_STICKY
                }
                startRunning()
                engine.setDestination(dest)
            }

            else -> {
                if (!NavHub.state.value.running) startRunning()
            }
        }
        return START_NOT_STICKY
    }

    @SuppressLint("MissingPermission")
    private fun startRunning() {
        val types =
            if (Build.VERSION.SDK_INT >= 29) {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION or ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE
            } else {
                0
            }
        ServiceCompat.startForeground(this, NOTIF_ID, notification(), types)
        NavHub.update { it.copy(running = true) }
        engine.start()
        link.start()
        val lm = getSystemService(Context.LOCATION_SERVICE) as LocationManager
        runCatching { lm.getLastKnownLocation(LocationManager.GPS_PROVIDER)?.let { onLocationChanged(it) } }
        lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 500L, 0f, this, Looper.getMainLooper())
    }

    private fun notification(): Notification {
        val nm = getSystemService(NotificationManager::class.java)
        if (Build.VERSION.SDK_INT >= 26) {
            nm.createNotificationChannel(
                NotificationChannel(CHANNEL, getString(R.string.notif_channel), NotificationManager.IMPORTANCE_LOW),
            )
        }
        val flags = PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), flags)
        val stop = PendingIntent.getService(this, 1, Intent(this, NavService::class.java).setAction(ACTION_STOP), flags)
        return NotificationCompat
            .Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_nav)
            .setContentTitle(getString(R.string.notif_title))
            .setContentText(getString(R.string.notif_text))
            .setOngoing(true)
            .setContentIntent(open)
            .addAction(0, getString(R.string.stop), stop)
            .build()
    }

    override fun onLocationChanged(location: Location) = engine.onLocation(location)

    @Deprecated("API < 29")
    override fun onStatusChanged(
        provider: String?,
        status: Int,
        extras: Bundle?,
    ) = Unit

    override fun onProviderEnabled(provider: String) = Unit

    override fun onProviderDisabled(provider: String) = Unit

    override fun onDestroy() {
        (getSystemService(Context.LOCATION_SERVICE) as LocationManager).removeUpdates(this)
        link.stop()
        scope.cancel()
        NavHub.update { NavState() }
        super.onDestroy()
    }

    companion object {
        private const val CHANNEL = "nav"
        private const val NOTIF_ID = 1
        const val ACTION_STOP = "stop"
        const val ACTION_DEST = "dest"
        const val EXTRA_NAME = "name"
        const val EXTRA_LAT = "lat"
        const val EXTRA_LON = "lon"

        fun start(ctx: Context) = ContextCompat.startForegroundService(ctx, Intent(ctx, NavService::class.java))

        /** dest = null → dừng dẫn đường (giữ kết nối + bản đồ). */
        fun navigate(
            ctx: Context,
            dest: Place?,
        ) {
            val i = Intent(ctx, NavService::class.java).setAction(ACTION_DEST)
            dest?.let { i.putExtra(EXTRA_NAME, it.name).putExtra(EXTRA_LAT, it.pos.lat).putExtra(EXTRA_LON, it.pos.lon) }
            ContextCompat.startForegroundService(ctx, i)
        }

        fun stop(ctx: Context) = ctx.startService(Intent(ctx, NavService::class.java).setAction(ACTION_STOP))
    }
}
