package dev.amitn.walkingpad.ui

import android.bluetooth.BluetoothAdapter
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.Settings
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LifecycleEventEffect
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import dev.amitn.walkingpad.PadController
import dev.amitn.walkingpad.Phase
import dev.amitn.walkingpad.UiState
import dev.amitn.walkingpad.ble.FoundDevice
import dev.amitn.walkingpad.ble.blePermissions
import dev.amitn.walkingpad.ble.hasBlePermissions
import dev.amitn.walkingpad.protocol.BeltState
import dev.amitn.walkingpad.protocol.PadMode
import dev.amitn.walkingpad.protocol.PadStatus
import dev.amitn.walkingpad.protocol.SPEED_MAX
import dev.amitn.walkingpad.protocol.SPEED_MIN
import java.util.Locale

class PadActions(
    val scan: () -> Unit = {},
    val connect: (FoundDevice) -> Unit = {},
    val disconnect: () -> Unit = {},
    val start: () -> Unit = {},
    val stop: () -> Unit = {},
    val nudge: (Int) -> Unit = {},
    val setTarget: (Int) -> Unit = {},
    val grantPermission: () -> Unit = {},
    val openAppSettings: () -> Unit = {},
    val enableBluetooth: () -> Unit = {},
    val copyLog: (String) -> Unit = {},
)

private val presets = listOf(20, 30, 40, 50, 60, 80, 100, 120)

/** Wires the stateless [PadScreen] to the controller, permissions and system dialogs. */
@Composable
fun PadApp(controller: PadController) {
    val context = LocalContext.current
    val ui by controller.ui.collectAsStateWithLifecycle()
    val log by controller.log.collectAsStateWithLifecycle()
    var granted by remember { mutableStateOf(hasBlePermissions(context)) }

    // Results are picked up in ON_RESUME below, which runs when either dialog closes.
    val permissionLauncher = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {}
    val bluetoothLauncher = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) {}

    LaunchedEffect(Unit) {
        if (!granted) permissionLauncher.launch(blePermissions)
    }
    LifecycleEventEffect(Lifecycle.Event.ON_RESUME) {
        granted = hasBlePermissions(context)
        if (granted) controller.scan()
    }

    val connected = ui.phase == Phase.CONNECTED
    val view = LocalView.current
    DisposableEffect(connected) {
        view.keepScreenOn = connected
        onDispose { view.keepScreenOn = false }
    }

    val actions = remember(controller) {
        PadActions(
            scan = controller::scan,
            connect = controller::connect,
            disconnect = controller::disconnect,
            start = controller::start,
            stop = controller::stop,
            nudge = controller::nudge,
            setTarget = controller::setTarget,
            grantPermission = { permissionLauncher.launch(blePermissions) },
            openAppSettings = {
                context.startActivity(
                    Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", context.packageName, null)),
                )
            },
            enableBluetooth = { bluetoothLauncher.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE)) },
            copyLog = { text ->
                val clipboard = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
                clipboard.setPrimaryClip(ClipData.newPlainText("WalkingPad log", text))
            },
        )
    }
    PadScreen(ui, log, granted, actions)
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PadScreen(ui: UiState, log: List<String>, granted: Boolean, actions: PadActions) {
    var showLog by rememberSaveable { mutableStateOf(false) }
    Scaffold(
        topBar = {
            TopAppBar(
                title = {
                    Column {
                        Text("WalkingPad")
                        Text(
                            subtitle(ui),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                },
                actions = {
                    TextButton(onClick = { showLog = !showLog }) { Text(if (showLog) "Hide log" else "Log") }
                    if (ui.phase == Phase.CONNECTED) {
                        TextButton(onClick = actions.disconnect) { Text("Disconnect") }
                    }
                },
            )
        },
    ) { padding ->
        Column(
            modifier = Modifier
                .padding(padding)
                .fillMaxSize()
                .verticalScroll(rememberScrollState())
                .padding(horizontal = 16.dp, vertical = 8.dp),
            verticalArrangement = Arrangement.spacedBy(16.dp),
        ) {
            when {
                !granted -> PermissionCard(actions)
                ui.phase == Phase.CONNECTED -> Controls(ui, actions)
                else -> Finder(ui, actions)
            }
            if (showLog) LogCard(log, actions.copyLog)
        }
    }
}

private fun subtitle(ui: UiState): String = when (ui.phase) {
    Phase.IDLE -> "Not connected"
    Phase.SCANNING -> "Searching"
    Phase.CONNECTING -> "Connecting to ${ui.deviceName.orEmpty()}"
    Phase.CONNECTED -> listOfNotNull(ui.deviceName, ui.protocolName).joinToString(" · ")
}

// ---- connected ----

@Composable
private fun Controls(ui: UiState, actions: PadActions) {
    val status = ui.status
    val belt = status?.belt

    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainer),
    ) {
        Column(
            modifier = Modifier.fillMaxWidth().padding(vertical = 20.dp, horizontal = 16.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Text(
                beltLabel(status),
                style = MaterialTheme.typography.labelLarge,
                color = if (belt == BeltState.RUNNING) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Row {
                Text(
                    status?.let { tenths(it.speedTenths) } ?: "–",
                    modifier = Modifier.alignByBaseline(),
                    fontSize = 88.sp,
                    lineHeight = 96.sp,
                    fontWeight = FontWeight.SemiBold,
                    style = MaterialTheme.typography.displayLarge.copy(fontFeatureSettings = "tnum"),
                )
                Text(
                    " km/h",
                    modifier = Modifier.alignByBaseline(),
                    style = MaterialTheme.typography.titleLarge,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            Spacer(Modifier.height(12.dp))
            Row(modifier = Modifier.fillMaxWidth()) {
                Stat("Time", status?.timeSec?.let(::duration), Modifier.weight(1f))
                Stat("Distance", status?.distanceM?.let { String.format(Locale.US, "%.2f km", it / 1000.0) }, Modifier.weight(1f))
                Stat("Steps", status?.steps?.let { String.format(Locale.US, "%,d", it) }, Modifier.weight(1f))
            }
        }
    }

    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainer),
    ) {
        Column(modifier = Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Target speed", style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
                Text(
                    "${tenths(ui.targetTenths)} km/h",
                    style = MaterialTheme.typography.headlineSmall.copy(fontFeatureSettings = "tnum"),
                    fontWeight = FontWeight.SemiBold,
                )
            }
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                for (delta in listOf(-5, -1, 1, 5)) {
                    val enabled = if (delta < 0) ui.targetTenths > SPEED_MIN else ui.targetTenths < SPEED_MAX
                    FilledTonalButton(
                        onClick = { actions.nudge(delta) },
                        enabled = enabled,
                        modifier = Modifier.weight(1f).height(64.dp),
                        contentPadding = PaddingValues(0.dp),
                    ) {
                        val sign = if (delta < 0) "−" else "+"
                        Text("$sign${tenths(kotlin.math.abs(delta))}", style = MaterialTheme.typography.titleLarge)
                    }
                }
            }
            for (row in presets.chunked(4)) {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    for (preset in row) {
                        val selected = preset == ui.targetTenths
                        val modifier = Modifier.weight(1f).height(48.dp)
                        val label = @Composable { Text("${preset / 10}", style = MaterialTheme.typography.titleMedium) }
                        if (selected) {
                            Button(onClick = { actions.setTarget(preset) }, modifier = modifier, contentPadding = PaddingValues(0.dp)) { label() }
                        } else {
                            FilledTonalButton(onClick = { actions.setTarget(preset) }, modifier = modifier, contentPadding = PaddingValues(0.dp)) { label() }
                        }
                    }
                }
            }
        }
    }

    Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        // Stop stays available in every state, including when the pad's state is unknown.
        Button(
            onClick = actions.stop,
            modifier = Modifier.weight(1f).height(76.dp),
            colors = ButtonDefaults.buttonColors(
                containerColor = MaterialTheme.colorScheme.error,
                contentColor = MaterialTheme.colorScheme.onError,
            ),
        ) { Text("Stop", style = MaterialTheme.typography.headlineSmall) }
        Button(
            onClick = actions.start,
            enabled = belt != BeltState.RUNNING && belt != BeltState.STARTING,
            modifier = Modifier.weight(1f).height(76.dp),
        ) { Text("Start", style = MaterialTheme.typography.headlineSmall) }
    }
}

@Composable
private fun Stat(label: String, value: String?, modifier: Modifier = Modifier) {
    Column(modifier = modifier, horizontalAlignment = Alignment.CenterHorizontally) {
        Text(value ?: "–", style = MaterialTheme.typography.titleMedium.copy(fontFeatureSettings = "tnum"))
        Text(label, style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

private fun beltLabel(status: PadStatus?): String {
    if (status == null) return "Waiting for the pad"
    val belt = when (status.belt) {
        BeltState.RUNNING -> "Running"
        BeltState.STARTING -> "Starting"
        BeltState.IDLE -> "Stopped"
        BeltState.STANDBY -> "Standby"
    }
    val mode = when (status.mode) {
        PadMode.AUTO -> "Auto mode"
        PadMode.MANUAL -> "Manual mode"
        else -> null
    }
    return listOfNotNull(belt, mode).joinToString(" · ")
}

private fun tenths(value: Int) = "${value / 10}.${value % 10}"

private fun duration(seconds: Int): String {
    val h = seconds / 3600
    val m = seconds % 3600 / 60
    val s = seconds % 60
    return if (h > 0) String.format(Locale.US, "%d:%02d:%02d", h, m, s) else String.format(Locale.US, "%d:%02d", m, s)
}

// ---- not connected ----

@Composable
private fun Finder(ui: UiState, actions: PadActions) {
    if (ui.bluetoothOff) {
        NoticeCard(
            title = "Bluetooth is off",
            body = "Turn it on to find your WalkingPad.",
            action = "Turn on Bluetooth",
            onAction = actions.enableBluetooth,
        )
        return
    }
    if (ui.phase == Phase.CONNECTING) {
        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(vertical = 8.dp)) {
            CircularProgressIndicator(modifier = Modifier.size(24.dp), strokeWidth = 3.dp)
            Spacer(Modifier.width(16.dp))
            Text("Connecting to ${ui.deviceName.orEmpty()}", style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
            TextButton(onClick = actions.disconnect) { Text("Cancel") }
        }
        return
    }

    ui.message?.let { message ->
        Card(
            modifier = Modifier.fillMaxWidth(),
            colors = CardDefaults.cardColors(
                containerColor = MaterialTheme.colorScheme.errorContainer,
                contentColor = MaterialTheme.colorScheme.onErrorContainer,
            ),
        ) { Text(message, modifier = Modifier.padding(16.dp)) }
    }

    val scanning = ui.phase == Phase.SCANNING
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.heightIn(min = 48.dp)) {
        if (scanning) {
            CircularProgressIndicator(modifier = Modifier.size(24.dp), strokeWidth = 3.dp)
            Spacer(Modifier.width(16.dp))
        }
        Text(
            when {
                scanning -> "Looking for your WalkingPad"
                ui.devices.isEmpty() -> "No pad found"
                else -> "Choose your pad"
            },
            style = MaterialTheme.typography.titleMedium,
            modifier = Modifier.weight(1f),
        )
        if (!scanning) Button(onClick = actions.scan) { Text("Scan") }
    }

    if (ui.devices.none { it.likelyPad }) {
        Text(
            "Switch the pad on and close the KS Fit app. The pad accepts one Bluetooth connection at a time, " +
                "so it stays hidden while another app is using it.",
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }

    for (device in ui.devices) {
        val tag = when {
            device.address == ui.lastAddress -> "Last used"
            device.likelyPad -> "WalkingPad"
            else -> null
        }
        Card(
            onClick = { actions.connect(device) },
            modifier = Modifier.fillMaxWidth(),
            colors = CardDefaults.cardColors(
                containerColor = if (tag != null) MaterialTheme.colorScheme.secondaryContainer else MaterialTheme.colorScheme.surfaceContainer,
            ),
        ) {
            Row(modifier = Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(device.name, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    Text(
                        "${device.address} · ${device.rssi} dBm",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                if (tag != null) Text(tag, style = MaterialTheme.typography.labelLarge)
            }
        }
    }
}

@Composable
private fun PermissionCard(actions: PadActions) {
    NoticeCard(
        title = "Bluetooth permission needed",
        body = "The app uses Bluetooth only to find and control your WalkingPad. " +
            "On Android 11 and earlier, Android asks for this as the Location permission.",
        action = "Allow",
        onAction = actions.grantPermission,
        secondary = "App settings",
        onSecondary = actions.openAppSettings,
    )
}

@Composable
private fun NoticeCard(
    title: String,
    body: String,
    action: String,
    onAction: () -> Unit,
    secondary: String? = null,
    onSecondary: () -> Unit = {},
) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainer),
    ) {
        Column(modifier = Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Text(title, style = MaterialTheme.typography.titleMedium)
            Text(body, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Button(onClick = onAction) { Text(action) }
                if (secondary != null) TextButton(onClick = onSecondary) { Text(secondary) }
            }
        }
    }
}

// ---- log ----

@Composable
private fun LogCard(log: List<String>, onCopy: (String) -> Unit) {
    val scroll = rememberScrollState()
    LaunchedEffect(log.size) { scroll.scrollTo(scroll.maxValue) }
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainerLow),
    ) {
        Column(modifier = Modifier.padding(start = 16.dp, end = 8.dp, top = 4.dp, bottom = 16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Log", style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
                TextButton(onClick = { onCopy(log.joinToString("\n")) }, enabled = log.isNotEmpty()) { Text("Copy") }
            }
            Text(
                if (log.isEmpty()) "Nothing yet" else log.joinToString("\n"),
                modifier = Modifier.heightIn(max = 280.dp).verticalScroll(scroll).padding(end = 8.dp),
                fontFamily = FontFamily.Monospace,
                fontSize = 11.sp,
                lineHeight = 15.sp,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}
