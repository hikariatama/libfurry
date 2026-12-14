package so.avx.libfurry.ui

import android.content.Intent
import android.net.Uri
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Add
import androidx.compose.material.icons.rounded.DeleteOutline
import androidx.compose.material.icons.rounded.Person
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import so.avx.libfurry.ActiveSheet
import so.avx.libfurry.BuildConfig
import so.avx.libfurry.MainUiState
import so.avx.libfurry.MainViewModel
import so.avx.libfurry.core.GridStyle
import so.avx.libfurry.core.MAX_COLUMNS
import so.avx.libfurry.core.MIN_COLUMNS
import so.avx.libfurry.core.ThemeMode
import kotlin.math.roundToInt

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AppModalSheets(
  state: MainUiState,
  viewModel: MainViewModel,
) {
  if (state.activeSheet == ActiveSheet.NONE) return
  val pal = LocalLibfurryPalette.current
  val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)

  ModalBottomSheet(
    onDismissRequest = { viewModel.closeSheet() },
    sheetState = sheetState,
    containerColor = pal.popoverFill,
    contentColor = pal.text,
  ) {
    when (state.activeSheet) {
      ActiveSheet.BLACKLIST -> BlacklistSheet(state, viewModel)
      ActiveSheet.ACCOUNT -> AccountSheet(state, viewModel)
      ActiveSheet.SETTINGS -> SettingsSheet(state, viewModel)
      ActiveSheet.NONE -> {}
    }
  }
}

@Composable
private fun BlacklistSheet(
  state: MainUiState,
  viewModel: MainViewModel,
) {
  val pal = LocalLibfurryPalette.current
  var newRule by remember { mutableStateOf("") }

  Column(
    modifier = Modifier
      .fillMaxWidth()
      .verticalScroll(rememberScrollState())
      .navigationBarsPadding()
      .padding(horizontal = 16.dp, vertical = 8.dp),
  ) {
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
      Column(modifier = Modifier.weight(1f)) {
        Text("Blacklist", color = pal.text, fontSize = 17.sp, fontWeight = FontWeight.SemiBold)
        val sub = when {
          state.blacklistSyncStatus.isNotEmpty() -> state.blacklistSyncStatus
          state.profile == null -> "Local rules (sign in to sync with e621)"
          else -> "${state.blacklistRules.size} rules"
        }
        Text(sub, color = pal.muted, fontSize = 12.sp)
      }
      Text(
        text = if (state.settings.blacklistPaused) "Paused" else "Active",
        color = if (state.settings.blacklistPaused) pal.blacklistBadgeFg else pal.muted,
        fontSize = 12.sp,
        fontWeight = FontWeight.Medium,
      )
      Spacer(Modifier.width(8.dp))
      Switch(
        checked = !state.settings.blacklistPaused,
        onCheckedChange = { enabled -> viewModel.setBlacklistPaused(!enabled) },
        colors = SwitchDefaults.colors(checkedThumbColor = pal.text, checkedTrackColor = pal.accent),
      )
    }

    if (state.hasInactiveBlacklistRules) {
      Spacer(Modifier.height(8.dp))
      Text(
        text = "Posts matching paused or disabled rules are highlighted with an amber border in the gallery.",
        color = pal.blacklistBadgeFg,
        fontSize = 12.sp,
      )
    }

    Spacer(Modifier.height(12.dp))
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
      OutlinedTextField(
        value = newRule,
        onValueChange = { newRule = it },
        placeholder = { Text("Add rule (e.g. gore, rating:e)", color = pal.placeholder, fontSize = 13.sp) },
        singleLine = true,
        modifier = Modifier.weight(1f),
      )
      Spacer(Modifier.width(8.dp))
      IconButton(
        onClick = {
          if (newRule.isNotBlank()) {
            viewModel.addBlacklistRule(newRule)
            newRule = ""
          }
        },
        modifier = Modifier
          .size(44.dp)
          .clip(RoundedCornerShape(12.dp))
          .background(pal.accentFill),
      ) {
        Icon(Icons.Rounded.Add, contentDescription = "Add rule", tint = pal.accent)
      }
    }

    Spacer(Modifier.height(12.dp))
    if (state.blacklistRules.isEmpty()) {
      Text("No blacklist rules yet.", color = pal.muted, fontSize = 13.sp, modifier = Modifier.padding(vertical = 12.dp))
    } else {
      state.blacklistRules.forEach { rule ->
        val inactive = state.settings.blacklistPaused || !rule.enabled
        Row(
          verticalAlignment = Alignment.CenterVertically,
          modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 4.dp)
            .clip(RoundedCornerShape(10.dp))
            .background(if (inactive) pal.blacklistWarnTint else pal.hoverFill)
            .border(
              1.dp,
              if (inactive) pal.blacklistWarnRing else pal.glassBorder,
              RoundedCornerShape(10.dp),
            )
            .padding(start = 12.dp, end = 4.dp, top = 4.dp, bottom = 4.dp),
        ) {
          Text(
            text = rule.text,
            color = if (inactive) pal.blacklistBadgeFg else pal.text,
            fontSize = 13.sp,
            maxLines = 2,
            overflow = TextOverflow.Ellipsis,
            modifier = Modifier.weight(1f),
          )
          Switch(
            checked = rule.enabled,
            onCheckedChange = { viewModel.toggleBlacklistRule(rule.text) },
            colors = SwitchDefaults.colors(checkedThumbColor = pal.text, checkedTrackColor = pal.accent),
          )
          IconButton(onClick = { viewModel.removeBlacklistRule(rule.text) }, modifier = Modifier.size(36.dp)) {
            Icon(Icons.Rounded.DeleteOutline, contentDescription = "Remove", tint = pal.muted, modifier = Modifier.size(18.dp))
          }
        }
      }
    }
    Spacer(Modifier.height(16.dp))
  }
}

@Composable
private fun AccountSheet(
  state: MainUiState,
  viewModel: MainViewModel,
) {
  val pal = LocalLibfurryPalette.current
  var username by remember { mutableStateOf("") }
  var apiKey by remember { mutableStateOf("") }

  Column(
    modifier = Modifier
      .fillMaxWidth()
      .navigationBarsPadding()
      .padding(horizontal = 16.dp, vertical = 10.dp),
  ) {
    Text("e621 Account", color = pal.text, fontSize = 17.sp, fontWeight = FontWeight.SemiBold)
    Spacer(Modifier.height(12.dp))

    if (state.profile != null) {
      Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
        Icon(Icons.Rounded.Person, contentDescription = null, tint = pal.accent, modifier = Modifier.size(22.dp))
        Spacer(Modifier.width(10.dp))
        Column(modifier = Modifier.weight(1f)) {
          Text(state.profile.name, color = pal.text, fontSize = 15.sp, fontWeight = FontWeight.SemiBold)
          Text("Stored encrypted in Android Keystore", color = pal.muted, fontSize = 12.sp)
        }
      }
      Spacer(Modifier.height(16.dp))
      Button(
        onClick = { viewModel.signOut() },
        colors = ButtonDefaults.buttonColors(containerColor = pal.hoverFill, contentColor = pal.text),
        modifier = Modifier.fillMaxWidth(),
      ) {
        Text("Sign out")
      }
    } else {
      Text(
        "Sign in with your e621 username and API key (Account → Manage API Access) to sync your blacklist, upvote, and favorite posts.",
        color = pal.muted,
        fontSize = 12.sp,
      )
      Spacer(Modifier.height(12.dp))
      OutlinedTextField(
        value = username,
        onValueChange = { username = it },
        label = { Text("Username") },
        singleLine = true,
        modifier = Modifier.fillMaxWidth(),
      )
      Spacer(Modifier.height(8.dp))
      OutlinedTextField(
        value = apiKey,
        onValueChange = { apiKey = it },
        label = { Text("API Key") },
        singleLine = true,
        visualTransformation = PasswordVisualTransformation(),
        modifier = Modifier.fillMaxWidth(),
      )
      if (state.accountError.isNotEmpty()) {
        Spacer(Modifier.height(8.dp))
        Text(state.accountError, color = pal.issueText, fontSize = 12.sp)
      }
      Spacer(Modifier.height(14.dp))
      Button(
        onClick = { viewModel.signIn(username, apiKey) },
        enabled = !state.accountBusy,
        colors = ButtonDefaults.buttonColors(containerColor = pal.accent, contentColor = pal.bg),
        modifier = Modifier.fillMaxWidth(),
      ) {
        if (state.accountBusy) {
          CircularProgressIndicator(color = pal.bg, strokeWidth = 2.dp, modifier = Modifier.size(18.dp))
        } else {
          Text("Sign in")
        }
      }
    }
    Spacer(Modifier.height(18.dp))
  }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun SettingsSheet(
  state: MainUiState,
  viewModel: MainViewModel,
) {
  val pal = LocalLibfurryPalette.current
  val context = LocalContext.current

  Column(
    modifier = Modifier
      .fillMaxWidth()
      .verticalScroll(rememberScrollState())
      .navigationBarsPadding()
      .padding(horizontal = 16.dp, vertical = 8.dp),
  ) {
    // Account row
    Row(
      verticalAlignment = Alignment.CenterVertically,
      modifier = Modifier
        .fillMaxWidth()
        .clip(RoundedCornerShape(14.dp))
        .background(pal.hoverFill)
        .clickable { viewModel.openSheet(ActiveSheet.ACCOUNT) }
        .padding(12.dp),
    ) {
      Icon(Icons.Rounded.Person, contentDescription = null, tint = pal.accent)
      Spacer(Modifier.width(10.dp))
      Column(modifier = Modifier.weight(1f)) {
        Text(state.profile?.name ?: "Sign in to e621", color = pal.text, fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
        Text(
          if (state.profile != null) "Sync blacklist & reactions" else "Optional — browse anonymously or connect account",
          color = pal.muted,
          fontSize = 11.sp,
        )
      }
    }

    Spacer(Modifier.height(16.dp))
    Text("Grid layout", color = pal.muted, fontSize = 12.sp, fontWeight = FontWeight.Medium)
    Spacer(Modifier.height(8.dp))
    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
      GridStyle.entries.forEach { st ->
        val sel = state.settings.gridStyle == st
        ChipOption(
          label = when (st) {
            GridStyle.MASONRY -> "Masonry"
            GridStyle.SQUARE -> "Square"
            GridStyle.APPLE -> "Original"
          },
          selected = sel,
          onClick = { viewModel.setGridStyle(st) },
        )
      }
    }

    Spacer(Modifier.height(12.dp))
    Row(verticalAlignment = Alignment.CenterVertically) {
      Text("Columns", color = pal.text, fontSize = 13.sp)
      Spacer(Modifier.weight(1f))
      Text("${state.settings.columns}", color = pal.accent, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
    }
    Slider(
      value = state.settings.columns.toFloat(),
      onValueChange = { viewModel.setColumns(it.roundToInt()) },
      valueRange = MIN_COLUMNS.toFloat()..MAX_COLUMNS.toFloat(),
      steps = (MAX_COLUMNS - MIN_COLUMNS - 1).coerceAtLeast(0),
      colors = SliderDefaults.colors(thumbColor = pal.accent, activeTrackColor = pal.accent),
    )

    Spacer(Modifier.height(8.dp))
    Text("Theme", color = pal.muted, fontSize = 12.sp, fontWeight = FontWeight.Medium)
    Spacer(Modifier.height(8.dp))
    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
      ThemeMode.entries.forEach { tm ->
        ChipOption(
          label = tm.name.lowercase().replaceFirstChar { it.uppercase() },
          selected = state.settings.themeMode == tm,
          onClick = { viewModel.setThemeMode(tm) },
        )
      }
    }

    if (state.settings.history.isNotEmpty()) {
      Spacer(Modifier.height(16.dp))
      Row(verticalAlignment = Alignment.CenterVertically) {
        Text("Recent searches", color = pal.muted, fontSize = 12.sp, fontWeight = FontWeight.Medium, modifier = Modifier.weight(1f))
        Text(
          "Clear",
          color = pal.accent,
          fontSize = 12.sp,
          modifier = Modifier.clickable { viewModel.clearHistory() },
        )
      }
      Spacer(Modifier.height(8.dp))
      FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        state.settings.history.take(10).forEach { q ->
          ChipOption(label = q, selected = false, onClick = { viewModel.searchTag(q) })
        }
      }
    }

    if (state.downloads.isNotEmpty()) {
      Spacer(Modifier.height(16.dp))
      Text("Recent downloads", color = pal.muted, fontSize = 12.sp, fontWeight = FontWeight.Medium)
      Spacer(Modifier.height(6.dp))
      state.downloads.take(5).forEach { job ->
        Row(modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp)) {
          Text("#${job.postId}", color = pal.text, fontSize = 12.sp, fontWeight = FontWeight.Medium)
          Spacer(Modifier.width(8.dp))
          Text(
            job.message.ifEmpty { job.status.name.lowercase() },
            color = pal.muted,
            fontSize = 12.sp,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
          )
        }
      }
    }

    Spacer(Modifier.height(16.dp))
    HorizontalDivider(color = pal.separator)
    Spacer(Modifier.height(12.dp))
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
      Column(modifier = Modifier.weight(1f)) {
        Text("libfurry v${BuildConfig.APP_VERSION}", color = pal.text, fontSize = 13.sp, fontWeight = FontWeight.Medium)
        Text(
          state.updateInfo?.let { "v${it.latestVersion} available on GitHub" } ?: "AGPL-3.0 · hikariatama/libfurry",
          color = if (state.updateInfo != null) pal.accent else pal.muted,
          fontSize = 11.sp,
        )
      }
      val upd = state.updateInfo
      if (upd != null) {
        ChipOption(
          label = "Download v${upd.latestVersion}",
          selected = true,
          onClick = {
            val url = upd.apkDownloadUrl ?: upd.htmlUrl
            context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
          },
        )
      } else {
        ChipOption(
          label = if (state.checkingUpdates) "Checking…" else "Check updates",
          selected = false,
          onClick = { if (!state.checkingUpdates) viewModel.checkForUpdates(silent = false) },
        )
      }
    }
    Spacer(Modifier.height(20.dp))
  }
}

@Composable
private fun ChipOption(
  label: String,
  selected: Boolean,
  onClick: () -> Unit,
) {
  val pal = LocalLibfurryPalette.current
  Box(
    modifier = Modifier
      .clip(RoundedCornerShape(12.dp))
      .background(if (selected) pal.accentFill else pal.hoverFill)
      .border(1.dp, if (selected) pal.accentBorder else pal.glassBorder, RoundedCornerShape(12.dp))
      .clickable(onClick = onClick)
      .padding(horizontal = 12.dp, vertical = 7.dp),
  ) {
    Text(
      text = label,
      color = if (selected) pal.accent else pal.text,
      fontSize = 12.sp,
      fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
      maxLines = 1,
      overflow = TextOverflow.Ellipsis,
    )
  }
}
