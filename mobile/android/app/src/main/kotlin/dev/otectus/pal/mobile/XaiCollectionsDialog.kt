package dev.otectus.pal.mobile

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.fragment.app.FragmentActivity
import dev.otectus.pal.mobile.data.MobileState
import dev.otectus.pal.mobile.data.PALRepository
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch
import kotlinx.serialization.json.*

/** Owner-only xAI persistent collection controls. Every cloud/storage change remains a reviewed signed action. */
@Composable
internal fun XaiCollectionsDialog(
    activity: FragmentActivity,
    repository: PALRepository,
    state: MobileState,
    sessionId: String,
    dismiss: () -> Unit,
) {
    val session = state.sessions.firstOrNull { it.id == sessionId }
    val canList = session != null && session.provider == "xai" && state.supports("owner.xaiCollections.list")
    if (!canList) {
        LaunchedEffect(Unit) { dismiss() }
        return
    }
    val canListOriginals = state.supports("owner.originalFiles.list")
    val canAttach = state.supports("owner.xaiCollections.attach")
    val canDetach = state.supports("owner.xaiCollections.detach")
    val canDelete = state.supports("owner.xaiCollections.delete")
    val canAddDoc = state.supports("owner.xaiCollections.addDocument")
    val canRemoveDoc = state.supports("owner.xaiCollections.removeDocument")
    val canCreate = state.supports("owner.xaiCollections.create")

    val scope = rememberCoroutineScope()
    var collections by remember { mutableStateOf<List<JsonObject>>(emptyList()) }
    var files by remember { mutableStateOf<List<JsonObject>>(emptyList()) }
    var selected by rememberSaveable { mutableStateOf("") }
    var name by rememberSaveable { mutableStateOf("") }
    var description by rememberSaveable { mutableStateOf("") }
    var maxResults by rememberSaveable { mutableStateOf("10") }
    var busy by remember { mutableStateOf(false) }
    var message by remember { mutableStateOf<String?>(null) }

    fun load() = scope.launch {
        if (!state.supports("owner.xaiCollections.list")) return@launch
        try {
            val listed = repository.read("owner.xaiCollections.list", buildJsonObject { put("sessionId", sessionId) })
            collections = (listed as? JsonObject)?.list("collections") ?: listed.objects()
            if (selected.isBlank() || collections.none { it.str("id") == selected }) {
                selected = collections.firstOrNull()?.str("id").orEmpty()
            }
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (failure: Exception) {
            message = failure.message
        }
        if (state.supports("owner.originalFiles.list")) {
            try {
                val originals = repository.read("owner.originalFiles.list", buildJsonObject { put("sessionId", sessionId) })
                files = (originals as? JsonObject)?.list("files") ?: originals.objects()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Exception) {
                message = failure.message
            }
        } else {
            files = emptyList()
        }
    }
    LaunchedEffect(sessionId, canListOriginals) { load() }

    fun signedAction(method: String, params: JsonObject, reason: String, success: String) {
        if (busy || !state.supports(method)) return
        busy = true; message = null
        scope.launch {
            try {
                signed(activity, repository, method, params, reason)
                message = success
                load()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Exception) {
                message = failure.message
            } finally {
                busy = false
            }
        }
    }
    AlertDialog(
        onDismissRequest = { if (!busy) dismiss() },
        title = { Text("xAI document collections") },
        text = { Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(PALLayout.small)) {
            Text("Collections persist in the selected named xAI account. PAL requires its separate Management key and asks before cloud storage changes.", style = MaterialTheme.typography.bodySmall)
            collections.forEach { row ->
                val id = row.str("id").orEmpty()
                Surface(shape = MaterialTheme.shapes.small, tonalElevation = if (selected == id) PALLayout.hairline else 0.dp) {
                    Column(Modifier.fillMaxWidth().padding(PALLayout.small)) {
                        FilterChip(selected == id, { selected = id }, { Text("${row.str("name")} · ${row.num("documentsCount") ?: 0} PDF(s)") })
                        Row(horizontalArrangement = Arrangement.spacedBy(PALLayout.small)) {
                            if (canAttach) TextButton({ signedAction("owner.xaiCollections.attach", buildJsonObject { put("sessionId", sessionId); put("collectionId", id); put("maxResults", maxResults.toIntOrNull()?.coerceIn(1, 50) ?: 10); put("acknowledgeSearch", true) }, "Let this conversation search ${row.str("name")}", "Collection attached") }, enabled = !busy) { Text("Attach") }
                            if (canDetach) TextButton({
                                if (busy || !state.supports("owner.xaiCollections.detach")) return@TextButton
                                busy = true; message = null
                                scope.launch {
                                    try {
                                        repository.mutate("owner.xaiCollections.detach", buildJsonObject { put("sessionId", sessionId); put("collectionId", id) })
                                        message = "Collection detached"; load()
                                    } catch (cancelled: CancellationException) {
                                        throw cancelled
                                    } catch (failure: Exception) {
                                        message = failure.message
                                    } finally {
                                        busy = false
                                    }
                                }
                            }, enabled = !busy) { Text("Detach") }
                            if (canDelete) TextButton({ signedAction("owner.xaiCollections.delete", buildJsonObject { put("sessionId", sessionId); put("collectionId", id); put("acknowledgeDeletion", true) }, "Permanently delete ${row.str("name")} from xAI", "Collection deleted") }, enabled = !busy) { Text("Delete") }
                        }
                    }
                }
            }
            if (canAttach) {
                OutlinedTextField(maxResults, { maxResults = it.filter(Char::isDigit).take(2) }, Modifier.fillMaxWidth(), label = { Text("Maximum search results (1–50)") }, singleLine = true)
            }
            if (canListOriginals && selected.isNotBlank() && files.isNotEmpty() && (canAddDoc || canRemoveDoc)) {
                Text("Uploaded original PDFs", style = MaterialTheme.typography.labelLarge)
                files.filter { it.str("provider") == "xai" && it.str("state") == "ready" }.forEach { file ->
                    Row(Modifier.fillMaxWidth()) {
                        Text(file.str("name").orEmpty(), Modifier.weight(1f), style = MaterialTheme.typography.bodySmall)
                        if (canAddDoc) TextButton({ signedAction("owner.xaiCollections.addDocument", buildJsonObject { put("sessionId", sessionId); put("collectionId", selected); put("originalFileId", file.str("id")); put("acknowledgeCloudStorage", true) }, "Persist this uploaded PDF in the selected xAI collection", "PDF added") }, enabled = !busy) { Text("Add") }
                        if (canRemoveDoc) TextButton({ signedAction("owner.xaiCollections.removeDocument", buildJsonObject { put("sessionId", sessionId); put("collectionId", selected); put("originalFileId", file.str("id")); put("acknowledgeRemoval", true) }, "Remove this PDF from the selected xAI collection", "PDF removed") }, enabled = !busy) { Text("Remove") }
                    }
                }
            }
            if (canCreate) {
                HorizontalDivider()
                Text("Create collection", style = MaterialTheme.typography.labelLarge)
                OutlinedTextField(name, { name = it.take(200) }, Modifier.fillMaxWidth(), label = { Text("Name") }, singleLine = true)
                OutlinedTextField(description, { description = it.take(2000) }, Modifier.fillMaxWidth(), label = { Text("Description (optional)") }, minLines = 2)
                Button({ signedAction("owner.xaiCollections.create", buildJsonObject { put("sessionId", sessionId); put("name", name.trim()); if (description.isNotBlank()) put("description", description.trim()); put("acknowledgeCloudStorage", true) }, "Create a persistent xAI collection named ${name.trim()}", "Collection created") }, enabled = name.isNotBlank() && !busy) { Text("Create") }
            }
            message?.let { Text(it, color = if (it.contains("failed", true) || it.contains("error", true)) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurfaceVariant) }
        } },
        confirmButton = { TextButton(dismiss, enabled = !busy) { Text("Done") } },
    )
}
