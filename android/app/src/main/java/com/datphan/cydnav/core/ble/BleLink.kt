package com.datphan.cydnav.core.ble

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.ParcelUuid
import android.util.Log
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.atomic.AtomicReference

enum class LinkState { OFF, SCANNING, CONNECTING, READY }

/**
 * Kết nối BLE tới CYD: quét → kết nối → MTU 247 → bật notify TX → sẵn sàng.
 * Ghi Write Without Response qua một hàng đợi, chờ onCharacteristicWrite từng gói (không dồn).
 * Mất kết nối thì tự quét lại khi [start] đang bật.
 */
@SuppressLint("MissingPermission") // quyền đã được xin ở UI trước khi chạy service
class BleLink(
    private val ctx: Context,
    private val scope: CoroutineScope,
) {
    private val _state = MutableStateFlow(LinkState.OFF)
    val state: StateFlow<LinkState> = _state
    private val _incoming = MutableSharedFlow<Incoming>(extraBufferCapacity = 16)
    val incoming: SharedFlow<Incoming> = _incoming

    private val adapter get() = (ctx.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager).adapter
    private var gatt: BluetoothGatt? = null
    private var rx: BluetoothGattCharacteristic? = null
    private var mtu = 23
    private var wanted = false
    private val framer = Framer()
    private val deframer = Deframer()

    private val queue = ConcurrentLinkedQueue<ByteArray>()
    private val latestPos = AtomicReference<ByteArray?>(null)
    private val wake = Channel<Unit>(Channel.CONFLATED)
    private var writeAck: CompletableDeferred<Boolean>? = null
    private var writer: Job? = null

    fun start() {
        if (wanted) return
        wanted = true
        writer = scope.launch { writerLoop() }
        scan()
    }

    fun stop() {
        wanted = false
        writer?.cancel()
        stopScan()
        gatt?.disconnect()
        gatt?.close()
        gatt = null
        queue.clear()
        _state.value = LinkState.OFF
    }

    /** Xếp bản tin vào hàng đợi (giữ thứ tự). */
    fun send(msg: ByteArray) {
        if (_state.value != LinkState.READY) return
        queue.add(msg)
        wake.trySend(Unit)
    }

    /** POS: chỉ giữ bản mới nhất, chen giữa các bản tin khác. */
    fun sendPos(msg: ByteArray) {
        if (_state.value != LinkState.READY) return
        latestPos.set(msg)
        wake.trySend(Unit)
    }

    val queued: Int get() = queue.size

    private suspend fun writerLoop() {
        while (scope.isActive) {
            val msg = latestPos.getAndSet(null) ?: queue.poll()
            if (msg == null) {
                wake.receive()
                continue
            }
            for (pkt in framer.frame(msg, mtu)) {
                if (!writePacket(pkt)) break
            }
        }
    }

    private suspend fun writePacket(pkt: ByteArray): Boolean {
        repeat(20) {
            val g = gatt ?: return false
            val c = rx ?: return false
            if (_state.value != LinkState.READY) return false
            val ack = CompletableDeferred<Boolean>()
            writeAck = ack
            val ok =
                if (Build.VERSION.SDK_INT >= 33) {
                    g.writeCharacteristic(c, pkt, BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE) ==
                        BluetoothStatusCodes.SUCCESS
                } else {
                    @Suppress("DEPRECATION")
                    c.writeType = BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
                    @Suppress("DEPRECATION")
                    c.value = pkt
                    @Suppress("DEPRECATION")
                    g.writeCharacteristic(c)
                }
            if (ok) {
                // chờ stack báo đã nhận gói; hết giờ thì nghỉ ngắn rồi đi tiếp
                withTimeoutOrNull(300) { ack.await() } ?: delay(8)
                return true
            }
            delay(15) // stack bận → thử lại
        }
        return false
    }

    private val scanCb =
        object : ScanCallback() {
            override fun onScanResult(
                callbackType: Int,
                result: ScanResult,
            ) {
                stopScan()
                connect(result.device)
            }

            override fun onScanFailed(errorCode: Int) {
                Log.w(TAG, "scan failed $errorCode")
                retryLater()
            }
        }

    private fun scan() {
        if (!wanted) return
        val a = adapter
        val scanner = a?.bluetoothLeScanner
        if (a == null || !a.isEnabled || scanner == null) {
            _state.value = LinkState.OFF
            retryLater()
            return
        }
        _state.value = LinkState.SCANNING
        val filters =
            listOf(
                ScanFilter.Builder().setServiceUuid(ParcelUuid(Protocol.SERVICE)).build(),
                ScanFilter.Builder().setDeviceName(Protocol.DEVICE_NAME).build(),
            )
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        scanner.startScan(filters, settings, scanCb)
    }

    private fun stopScan() {
        runCatching { adapter?.bluetoothLeScanner?.stopScan(scanCb) }
    }

    private fun retryLater() {
        scope.launch {
            delay(3_000)
            if (wanted && _state.value != LinkState.READY && gatt == null) scan()
        }
    }

    private fun connect(d: BluetoothDevice) {
        _state.value = LinkState.CONNECTING
        gatt = d.connectGatt(ctx, false, cb, BluetoothDevice.TRANSPORT_LE)
    }

    private fun dropped() {
        gatt?.close()
        gatt = null
        rx = null
        mtu = 23
        queue.clear()
        latestPos.set(null)
        writeAck?.complete(false)
        _state.value = if (wanted) LinkState.SCANNING else LinkState.OFF
        retryLater()
    }

    private val cb =
        object : BluetoothGattCallback() {
            override fun onConnectionStateChange(
                g: BluetoothGatt,
                status: Int,
                newState: Int,
            ) {
                if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                    g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
                    if (!g.requestMtu(Protocol.MTU)) g.discoverServices()
                } else {
                    dropped()
                }
            }

            override fun onMtuChanged(
                g: BluetoothGatt,
                newMtu: Int,
                status: Int,
            ) {
                if (status == BluetoothGatt.GATT_SUCCESS) mtu = newMtu
                g.discoverServices()
            }

            override fun onServicesDiscovered(
                g: BluetoothGatt,
                status: Int,
            ) {
                val s = g.getService(Protocol.SERVICE)
                val tx = s?.getCharacteristic(Protocol.TX)
                rx = s?.getCharacteristic(Protocol.RX)
                if (tx == null || rx == null) {
                    g.disconnect()
                    return
                }
                g.setCharacteristicNotification(tx, true)
                val d = tx.getDescriptor(Protocol.CCCD) ?: return
                val v = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                if (Build.VERSION.SDK_INT >= 33) {
                    g.writeDescriptor(d, v)
                } else {
                    @Suppress("DEPRECATION")
                    d.value = v
                    @Suppress("DEPRECATION")
                    g.writeDescriptor(d)
                }
            }

            override fun onDescriptorWrite(
                g: BluetoothGatt,
                d: BluetoothGattDescriptor,
                status: Int,
            ) {
                _state.value = LinkState.READY
                wake.trySend(Unit)
            }

            override fun onCharacteristicWrite(
                g: BluetoothGatt,
                c: BluetoothGattCharacteristic,
                status: Int,
            ) {
                writeAck?.complete(status == BluetoothGatt.GATT_SUCCESS)
            }

            override fun onCharacteristicChanged(
                g: BluetoothGatt,
                c: BluetoothGattCharacteristic,
                value: ByteArray,
            ) {
                onPacket(value)
            }

            @Deprecated("API < 33")
            override fun onCharacteristicChanged(
                g: BluetoothGatt,
                c: BluetoothGattCharacteristic,
            ) {
                @Suppress("DEPRECATION")
                onPacket(c.value ?: return)
            }
        }

    private fun onPacket(pkt: ByteArray) {
        val msg = deframer.push(pkt) ?: return
        Incoming.parse(msg)?.let { _incoming.tryEmit(it) }
    }

    companion object {
        private const val TAG = "BleLink"
    }
}
