package so.avx.libfurry.ui

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.itemsIndexed
import androidx.compose.foundation.lazy.grid.rememberLazyGridState
import androidx.compose.foundation.lazy.staggeredgrid.LazyVerticalStaggeredGrid
import androidx.compose.foundation.lazy.staggeredgrid.StaggeredGridCells
import androidx.compose.foundation.lazy.staggeredgrid.itemsIndexed
import androidx.compose.foundation.lazy.staggeredgrid.rememberLazyStaggeredGridState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Block
import androidx.compose.material.icons.rounded.Close
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Search
import androidx.compose.material.icons.rounded.Tune
import androidx.compose.material.icons.rounded.VisibilityOff
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import coil3.compose.AsyncImage
import so.avx.libfurry.ActiveSheet
import so.avx.libfurry.MainUiState
import so.avx.libfurry.MainViewModel
import so.avx.libfurry.R
import so.avx.libfurry.core.GallerySlot
import so.avx.libfurry.core.GridStyle
import so.avx.libfurry.core.RatingFilter
import so.avx.libfurry.core.SearchLogic

@Composable
fun GalleryScreen(
  state: MainUiState,
  viewModel: MainViewModel,
) {
  val pal = LocalLibfurryPalette.current
  val focusManager = LocalFocusManager.current
  val dimReacted = remember(state.submittedQuery) { !SearchLogic.requestsReactedPosts(state.submittedQuery) }

  Box(modifier = Modifier.fillMaxSize()) {
    TiledBackground()

    // Grid body
    when {
      state.loading && state.slots.isEmpty() -> {
        Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
          CircularProgressIndicator(color = pal.accent, strokeWidth = 2.5.dp)
        }
      }
      state.slots.isEmpty() -> {
        EmptyStateView(
          state = state,
          onRetry = { viewModel.refreshSearch() },
          onOpenBlacklist = { viewModel.openSheet(ActiveSheet.BLACKLIST) },
        )
      }
      state.settings.gridStyle == GridStyle.MASONRY -> {
        val gridState = rememberLazyStaggeredGridState()
        val nearEnd by remember(state.slots.size) {
          derivedStateOf {
            val last = gridState.layoutInfo.visibleItemsInfo.lastOrNull()?.index ?: 0
            state.slots.isNotEmpty() && last >= state.slots.size - (state.settings.columns * 4)
          }
        }
        LaunchedEffect(nearEnd, state.hasNextPage, state.loadingMore) {
          if (nearEnd && state.hasNextPage && !state.loadingMore) viewModel.loadNextPage()
        }
        LazyVerticalStaggeredGrid(
          columns = StaggeredGridCells.Fixed(state.settings.columns),
          state = gridState,
          contentPadding = PaddingValues(start = 10.dp, end = 10.dp, top = 112.dp, bottom = 88.dp),
          horizontalArrangement = Arrangement.spacedBy(8.dp),
          verticalItemSpacing = 8.dp,
          modifier = Modifier.fillMaxSize(),
        ) {
          itemsIndexed(state.slots, key = { _, s -> s.post.id }) { _, slot ->
            GalleryTile(
              slot = slot,
              gridStyle = GridStyle.MASONRY,
              dimReacted = dimReacted,
              blacklistPaused = state.settings.blacklistPaused,
              onClick = { viewModel.openViewer(slot.post.id) },
              onLongClickBypassed = { rules ->
                val prefix = if (state.settings.blacklistPaused) "Blacklist paused" else "Disabled blacklist"
                viewModel.showToast("$prefix: ${rules.joinToString(", ")}")
              },
            )
          }
        }
      }
      else -> {
        val gridState = rememberLazyGridState()
        val nearEnd by remember(state.slots.size) {
          derivedStateOf {
            val last = gridState.layoutInfo.visibleItemsInfo.lastOrNull()?.index ?: 0
            state.slots.isNotEmpty() && last >= state.slots.size - (state.settings.columns * 4)
          }
        }
        LaunchedEffect(nearEnd, state.hasNextPage, state.loadingMore) {
          if (nearEnd && state.hasNextPage && !state.loadingMore) viewModel.loadNextPage()
        }
        LazyVerticalGrid(
          columns = GridCells.Fixed(state.settings.columns),
          state = gridState,
          contentPadding = PaddingValues(start = 10.dp, end = 10.dp, top = 112.dp, bottom = 88.dp),
          horizontalArrangement = Arrangement.spacedBy(8.dp),
          verticalArrangement = Arrangement.spacedBy(8.dp),
          modifier = Modifier.fillMaxSize(),
        ) {
          itemsIndexed(state.slots, key = { _, s -> s.post.id }) { _, slot ->
            GalleryTile(
              slot = slot,
              gridStyle = state.settings.gridStyle,
              dimReacted = dimReacted,
              blacklistPaused = state.settings.blacklistPaused,
              onClick = { viewModel.openViewer(slot.post.id) },
              onLongClickBypassed = { rules ->
                val prefix = if (state.settings.blacklistPaused) "Blacklist paused" else "Disabled blacklist"
                viewModel.showToast("$prefix: ${rules.joinToString(", ")}")
              },
            )
          }
        }
      }
    }

    // Floating frosted top search pill + autocomplete dropdown
    Column(
      modifier = Modifier
        .align(Alignment.TopCenter)
        .fillMaxWidth()
        .statusBarsPadding()
        .padding(horizontal = 12.dp, vertical = 8.dp),
    ) {
      Row(
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier
          .fillMaxWidth()
          .height(48.dp)
          .clip(RoundedCornerShape(24.dp))
          .background(pal.glassFill)
          .border(1.dp, pal.glassBorder, RoundedCornerShape(24.dp))
          .padding(start = 14.dp, end = 6.dp),
      ) {
        Image(
          painter = painterResource(R.drawable.libfurry_logo),
          contentDescription = "libfurry",
          colorFilter = if (pal.light) ColorFilter.tint(pal.text) else null,
          modifier = Modifier
            .height(16.dp)
            .clickable { viewModel.submitSearch("") },
        )
        Spacer(Modifier.width(10.dp))
        Box(modifier = Modifier.weight(1f), contentAlignment = Alignment.CenterStart) {
          if (state.draftQuery.isEmpty()) {
            Text(
              text = "Search tags…",
              color = pal.placeholder,
              fontSize = 14.sp,
              maxLines = 1,
              overflow = TextOverflow.Ellipsis,
            )
          }
          BasicTextField(
            value = state.draftQuery,
            onValueChange = { viewModel.onDraftQueryChanged(it) },
            singleLine = true,
            textStyle = TextStyle(color = pal.text, fontSize = 14.sp),
            cursorBrush = SolidColor(pal.accent),
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
            keyboardActions = KeyboardActions(
              onSearch = {
                focusManager.clearFocus()
                viewModel.submitSearch()
              },
            ),
            modifier = Modifier.fillMaxWidth(),
          )
        }
        if (state.draftQuery.isNotEmpty()) {
          IconButton(
            onClick = { viewModel.onDraftQueryChanged("") },
            modifier = Modifier.size(34.dp),
          ) {
            Icon(Icons.Rounded.Close, contentDescription = "Clear", tint = pal.muted, modifier = Modifier.size(18.dp))
          }
        }
        IconButton(
          onClick = {
            focusManager.clearFocus()
            viewModel.submitSearch()
          },
          modifier = Modifier.size(36.dp),
        ) {
          Icon(Icons.Rounded.Search, contentDescription = "Search", tint = pal.text, modifier = Modifier.size(20.dp))
        }
        Box {
          IconButton(
            onClick = { viewModel.openSheet(ActiveSheet.BLACKLIST) },
            modifier = Modifier.size(36.dp),
          ) {
            Icon(
              Icons.Rounded.Block,
              contentDescription = "Blacklist",
              tint = if (state.hasInactiveBlacklistRules) pal.blacklistBadgeFg else pal.text,
              modifier = Modifier.size(20.dp),
            )
          }
          if (state.hasInactiveBlacklistRules) {
            Box(
              modifier = Modifier
                .align(Alignment.TopEnd)
                .padding(top = 6.dp, end = 6.dp)
                .size(7.dp)
                .clip(CircleShape)
                .background(pal.blacklistWarnRing),
            )
          }
        }
        IconButton(
          onClick = { viewModel.openSheet(ActiveSheet.SETTINGS) },
          modifier = Modifier.size(36.dp),
        ) {
          Icon(Icons.Rounded.Tune, contentDescription = "Menu", tint = pal.text, modifier = Modifier.size(20.dp))
        }
      }

      // Quick rating filter bar
      Row(
        horizontalArrangement = Arrangement.spacedBy(6.dp),
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier.padding(top = 6.dp, start = 4.dp),
      ) {
        RatingFilter.entries.forEach { rf ->
          val active = state.settings.ratingFilter == rf
          val label = when (rf) {
            RatingFilter.ALL -> "All"
            RatingFilter.SAFE -> "Safe"
            RatingFilter.QUESTIONABLE -> "Q"
            RatingFilter.EXPLICIT -> "E"
          }
          Box(
            modifier = Modifier
              .clip(RoundedCornerShape(14.dp))
              .background(if (active) pal.accentFill else pal.glassFill)
              .border(1.dp, if (active) pal.accentBorder else pal.glassBorder, RoundedCornerShape(14.dp))
              .clickable { viewModel.setRatingFilter(rf) }
              .padding(horizontal = 10.dp, vertical = 4.dp),
          ) {
            Text(
              text = label,
              color = if (active) pal.accent else pal.muted,
              fontSize = 11.sp,
              fontWeight = if (active) FontWeight.SemiBold else FontWeight.Medium,
            )
          }
        }
        Spacer(Modifier.weight(1f))
        if (state.loadingMore) {
          CircularProgressIndicator(color = pal.accent, strokeWidth = 2.dp, modifier = Modifier.size(16.dp))
        } else {
          Box(
            modifier = Modifier
              .clip(RoundedCornerShape(14.dp))
              .background(pal.glassFill)
              .border(1.dp, pal.glassBorder, RoundedCornerShape(14.dp))
              .clickable { viewModel.refreshSearch() }
              .padding(horizontal = 8.dp, vertical = 4.dp),
          ) {
            Icon(Icons.Rounded.Refresh, contentDescription = "Refresh", tint = pal.muted, modifier = Modifier.size(14.dp))
          }
        }
      }

      // Autocomplete suggestions dropdown
      if (state.suggestions.isNotEmpty()) {
        Column(
          modifier = Modifier
            .padding(top = 6.dp)
            .fillMaxWidth()
            .clip(RoundedCornerShape(16.dp))
            .background(pal.popoverFill)
            .border(1.dp, pal.glassBorder, RoundedCornerShape(16.dp))
            .padding(vertical = 4.dp),
        ) {
          state.suggestions.forEach { sug ->
            Row(
              verticalAlignment = Alignment.CenterVertically,
              modifier = Modifier
                .fillMaxWidth()
                .clickable { viewModel.applySuggestion(sug.name) }
                .padding(horizontal = 14.dp, vertical = 9.dp),
            ) {
              Text(sug.name, color = pal.text, fontSize = 13.sp, modifier = Modifier.weight(1f), maxLines = 1, overflow = TextOverflow.Ellipsis)
              Text("${sug.postCount}", color = pal.muted, fontSize = 11.sp)
            }
          }
        }
      }
    }

    // Optional update banner at bottom
    val upd = state.updateInfo
    if (upd != null) {
      Row(
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier
          .align(Alignment.BottomCenter)
          .navigationBarsPadding()
          .padding(horizontal = 16.dp, vertical = 14.dp)
          .clip(RoundedCornerShape(20.dp))
          .background(pal.popoverFill)
          .border(1.dp, pal.accentBorder, RoundedCornerShape(20.dp))
          .clickable { viewModel.openSheet(ActiveSheet.SETTINGS) }
          .padding(horizontal = 14.dp, vertical = 10.dp),
      ) {
        Text("Update v${upd.latestVersion} available", color = pal.text, fontSize = 13.sp, fontWeight = FontWeight.Medium)
        Spacer(Modifier.width(10.dp))
        Text("Open", color = pal.accent, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
      }
    }
  }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun GalleryTile(
  slot: GallerySlot,
  gridStyle: GridStyle,
  dimReacted: Boolean,
  blacklistPaused: Boolean,
  onClick: () -> Unit,
  onLongClickBypassed: (List<String>) -> Unit,
) {
  val pal = LocalLibfurryPalette.current
  val post = slot.post
  val shape = RoundedCornerShape(10.dp)
  val isBypassed = slot.bypassedBlacklistRules.isNotEmpty()
  val alpha = if (dimReacted && post.isReacted) 0.35f else 1f
  val aspect = when (gridStyle) {
    GridStyle.SQUARE -> 1f
    GridStyle.APPLE -> 1f
    GridStyle.MASONRY -> post.ratio
  }

  Box(
    modifier = Modifier
      .fillMaxWidth()
      .aspectRatio(aspect)
      .alpha(alpha)
      .clip(shape)
      .background(pal.skeleton)
      .combinedClickable(
        onClick = onClick,
        onLongClick = {
          if (isBypassed) onLongClickBypassed(slot.bypassedBlacklistRules)
        },
      ),
  ) {
    AsyncImage(
      model = post.bestThumbUrl,
      contentDescription = "Post #${post.id}",
      contentScale = if (gridStyle == GridStyle.APPLE) ContentScale.Fit else ContentScale.Crop,
      modifier = Modifier
        .fillMaxSize()
        .background(pal.tileBg),
    )

    // Standard subtle tile border or amber bypassed-blacklist highlight
    if (isBypassed) {
      Box(
        modifier = Modifier
          .fillMaxSize()
          .background(pal.blacklistWarnTint)
          .border(2.dp, pal.blacklistWarnRing, shape),
      )
      val first = slot.bypassedBlacklistRules.first()
      val extra = slot.bypassedBlacklistRules.size - 1
      val badgeLabel = if (extra > 0) "$first +$extra" else first
      Row(
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier
          .align(Alignment.TopStart)
          .padding(5.dp)
          .clip(RoundedCornerShape(7.dp))
          .background(pal.blacklistBadgeBg)
          .border(1.dp, pal.blacklistWarnRing, RoundedCornerShape(7.dp))
          .padding(horizontal = 5.dp, vertical = 3.dp),
      ) {
        Icon(
          Icons.Rounded.VisibilityOff,
          contentDescription = if (blacklistPaused) "Blacklist paused" else "Disabled blacklist rule",
          tint = pal.blacklistBadgeFg,
          modifier = Modifier.size(12.dp),
        )
        Spacer(Modifier.width(3.dp))
        Text(
          text = badgeLabel,
          color = pal.blacklistBadgeFg,
          fontSize = 10.sp,
          fontWeight = FontWeight.SemiBold,
          maxLines = 1,
          overflow = TextOverflow.Ellipsis,
        )
      }
    } else {
      Box(
        modifier = Modifier
          .fillMaxSize()
          .border(0.75.dp, pal.tileBorder, shape),
      )
    }

    // Motion badge (Video / GIF / APNG)
    if (post.isMotion) {
      Box(
        contentAlignment = Alignment.Center,
        modifier = Modifier
          .align(Alignment.BottomEnd)
          .padding(5.dp)
          .size(22.dp)
          .clip(RoundedCornerShape(7.dp))
          .background(pal.motionBadgeBg),
      ) {
        Icon(
          Icons.Rounded.PlayArrow,
          contentDescription = "Motion",
          tint = pal.motionBadgeFg,
          modifier = Modifier.size(14.dp),
        )
      }
    }
  }
}

@Composable
private fun EmptyStateView(
  state: MainUiState,
  onRetry: () -> Unit,
  onOpenBlacklist: () -> Unit,
) {
  val pal = LocalLibfurryPalette.current
  val msg = when {
    state.error.isNotEmpty() -> state.error
    state.hiddenByBlacklistCount > 0 && state.hiddenByReactedCount == 0 -> "Posts hidden by blacklist"
    state.hiddenByReactedCount > 0 && state.hiddenByBlacklistCount == 0 -> "Posts already upvoted or favorited"
    state.hiddenByBlacklistCount + state.hiddenByReactedCount > 0 -> "All posts filtered out"
    else -> "No posts found"
  }
  Column(
    horizontalAlignment = Alignment.CenterHorizontally,
    verticalArrangement = Arrangement.Center,
    modifier = Modifier
      .fillMaxSize()
      .padding(32.dp),
  ) {
    Text(msg, color = pal.muted, fontSize = 15.sp, fontWeight = FontWeight.Medium)
    Spacer(Modifier.height(14.dp))
    Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
      Box(
        modifier = Modifier
          .clip(RoundedCornerShape(18.dp))
          .background(pal.glassFill)
          .border(1.dp, pal.glassBorder, RoundedCornerShape(18.dp))
          .clickable(onClick = onRetry)
          .padding(horizontal = 16.dp, vertical = 9.dp),
      ) {
        Text("Retry", color = pal.text, fontSize = 13.sp, fontWeight = FontWeight.Medium)
      }
      if (state.hiddenByBlacklistCount > 0) {
        Box(
          modifier = Modifier
            .clip(RoundedCornerShape(18.dp))
            .background(pal.accentFill)
            .border(1.dp, pal.accentBorder, RoundedCornerShape(18.dp))
            .clickable(onClick = onOpenBlacklist)
            .padding(horizontal = 16.dp, vertical = 9.dp),
        ) {
          Text("Blacklist", color = pal.accent, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
        }
      }
    }
  }
}
