package dev.otectus.pal.mobile

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import androidx.test.platform.app.InstrumentationRegistry
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal data class ValidatedTransportFlags(
    val cellular: Boolean,
    val vpn: Boolean,
) {
    val satisfied: Boolean get() = cellular && vpn
}

internal class ValidatedNetworkTracker<K : Any> {
    private val lock = Any()
    private val networks = LinkedHashMap<K, ValidatedTransportFlags>()
    private val ready = CountDownLatch(1)

    fun update(network: K, flags: ValidatedTransportFlags) {
        synchronized(lock) {
            networks[network] = flags
            if (snapshotLocked().satisfied) ready.countDown()
        }
    }

    fun remove(network: K) {
        synchronized(lock) {
            networks.remove(network)
        }
    }

    fun await(timeoutMs: Long): ValidatedTransportFlags {
        if (timeoutMs > 0L) ready.await(timeoutMs, TimeUnit.MILLISECONDS)
        return synchronized(lock) { snapshotLocked() }
    }

    private fun snapshotLocked(): ValidatedTransportFlags {
        var cellular = false
        var vpn = false
        for (flags in networks.values) {
            if (flags.cellular) cellular = true
            if (flags.vpn) vpn = true
        }
        return ValidatedTransportFlags(cellular = cellular, vpn = vpn)
    }
}

internal fun validatedTransportFlags(capabilities: NetworkCapabilities?): ValidatedTransportFlags {
    if (capabilities == null) return ValidatedTransportFlags(cellular = false, vpn = false)
    val validatedInternet =
        capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET) &&
            capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)
    if (!validatedInternet) return ValidatedTransportFlags(cellular = false, vpn = false)
    return ValidatedTransportFlags(
        cellular = capabilities.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR),
        vpn = capabilities.hasTransport(NetworkCapabilities.TRANSPORT_VPN),
    )
}

internal fun <K : Any> awaitValidatedCellularAndVpn(
    timeoutMs: Long = 1_500L,
    register: (ValidatedNetworkTracker<K>) -> (() -> Unit),
) {
    val tracker = ValidatedNetworkTracker<K>()
    var unregister: (() -> Unit)? = null
    val snapshot = try {
        unregister = register(tracker)
        tracker.await(timeoutMs)
    } finally {
        runCatching { unregister?.invoke() }
    }
    check(snapshot.cellular) { "No validated cellular network is active" }
    check(snapshot.vpn) { "No validated VPN/Tailscale network is active" }
}

internal fun requireCellularAndVpnIfRequested(context: Context, timeoutMs: Long = 1_500L) {
    if (InstrumentationRegistry.getArguments().getString("palRequireCellular") != "true") return
    val connectivity = context.getSystemService(ConnectivityManager::class.java)
    val request = NetworkRequest.Builder()
        .removeCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN)
        .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
        .addCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)
        .build()
    awaitValidatedCellularAndVpn<Network>(timeoutMs) { tracker ->
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) {
                tracker.update(network, validatedTransportFlags(connectivity.getNetworkCapabilities(network)))
            }

            override fun onCapabilitiesChanged(network: Network, networkCapabilities: NetworkCapabilities) {
                tracker.update(network, validatedTransportFlags(networkCapabilities))
            }

            override fun onLost(network: Network) {
                tracker.remove(network)
            }
        }
        connectivity.registerNetworkCallback(request, callback)
        return@awaitValidatedCellularAndVpn { connectivity.unregisterNetworkCallback(callback) }
    }
}
