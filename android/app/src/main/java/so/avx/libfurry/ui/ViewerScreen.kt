package so.avx.libfurry.ui

import android.content.Intent
import android.net.Uri
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.pager.HorizontalPager
import androidx.compose.foundation.pager.rememberPagerState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ArrowBack
import androidx.compose.material.icons.rounded.Add
import androidx.compose.material.icons.rounded.ArrowUpward
import androidx.compose.material.icons.rounded.Download
import androidx.compose.material.icons.rounded.Favorite
import androidx.compose.material.icons.rounded.FavoriteBorder
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.OpenInBrowser
import androidx.compose.material.icons.rounded.Remove
import androidx.compose.material.icons.rounded.Share
import androidx.compose.material.icons.rounded.Tag
import androidx.compose.material.icons.rounded.VisibilityOff
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.media3.common.MediaItem
import androidx.media3.common.Player
import androidx.media3.common.util.UnstableApi
import androidx.media3.datasource.okhttp.OkHttpDataSource
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.exoplayer.source.DefaultMediaSourceFactory
import androidx.media3.ui.PlayerView
import coil3.compose.AsyncImage
import so.avx.libfurry.LibfurryApp
import so.avx.libfurry.MainUiState
import so.avx.libfurry.MainViewModel
import so.avx.libfurry.core.GallerySlot
import so.avx.libfurry.core.Post
import so.avx.libfurry.core.PostDetail
import so.avx.libfurry.core.SearchLogic

private enum class ViewerSheetMode { NONE, TAGS, DETAILS }

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ViewerScreen(
  state: MainUiState,
  viewModel: MainViewModel,
) {
  val pal = LocalLibfurryPalette.current
  val context = LocalContext.current
  val initialIndex = remember(state.openPostId, state.slots) {
    state.slots.indexOfFirst { it.post.id == state.openPostId }.coerceAtLeast(0)
  }
  if (state.slots.isEmpty()) return

  val pagerState = rememberPagerState(initialPage = initialIndex, pageCount = { state.slots.size })
  var chromeVisible by remember { mutableStateOf(true) }
  var sheetMode by remember { mutableStateOf(ViewerSheetMode.NONE) }
  var currentZoom by remember { mutableFloatStateOf(1f) }

  val currentSlot: GallerySlot = state.slots.getOrElse(pagerState.currentPage) { state.slots.first() }
  val currentPost: Post = currentSlot.post

  LaunchedEffect(currentPost.id) {
    currentZoom = 1f
    viewModel.loadPostDetail(currentPost.id)
    if (pagerState.currentPage >= state.slots.size - 6 && state.hasNextPage && !state.loadingMore) {
      viewModel.loadNextPage()
    }
  }

  Box(
    modifier = Modifier
      .fillMaxSize()
      .background(pal.viewerBackdrop),
  ) {
    HorizontalPager(
      state = pagerState,
      userScrollEnabled = currentZoom <= 1.02f,
      modifier = Modifier.fillMaxSize(),
    ) { page ->
      val slot = state.slots[page]
      val post = slot.post
      val isCurrent = page == pagerState.currentPage
      if (post.isVideo) {
        VideoMediaPage(
          post = post,
          active = isCurrent,
          onToggleChrome = { chromeVisible = !chromeVisible },
        )
      } else {
        ZoomableImagePage(
          post = post,
          onZoomChanged = { z -> if (isCurrent) currentZoom = z },
          onSingleTap = { chromeVisible = !chromeVisible },
        )
      }
    }

    if (chromeVisible) {
      // Top glass bar
      Row(
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier
          .align(Alignment.TopCenter)
          .statusBarsPadding()
          .padding(horizontal = 12.dp, vertical = 10.dp)
          .fillMaxWidth()
          .height(46.dp)
          .clip(RoundedCornerShape(23.dp))
          .background(pal.glassFill)
          .border(1.dp, pal.glassBorder, RoundedCornerShape(23.dp))
          .padding(horizontal = 6.dp),
      ) {
        IconButton(onClick = { viewModel.closeViewer() }, modifier = Modifier.size(36.dp)) {
          Icon(Icons.AutoMirrored.Rounded.ArrowBack, contentDescription = "Back", tint = pal.text)
        }
        Text(
          text = "#${currentPost.id}",
          color = pal.muted,
          fontSize = 13.sp,
          fontWeight = FontWeight.Medium,
          modifier = Modifier.padding(horizontal = 4.dp),
        )
        if (currentSlot.bypassedBlacklistRules.isNotEmpty()) {
          val first = currentSlot.bypassedBlacklistRules.first()
          val extra = currentSlot.bypassedBlacklistRules.size - 1
          Row(
            verticalAlignment = Alignment.CenterVertically,
            modifier = Modifier
              .padding(start = 4.dp)
              .clip(RoundedCornerShape(12.dp))
              .background(pal.blacklistBadgeBg)
              .border(1.dp, pal.blacklistWarnRing, RoundedCornerShape(12.dp))
              .clickable { sheetMode = ViewerSheetMode.TAGS }
              .padding(horizontal = 8.dp, vertical = 4.dp),
          ) {
            Icon(Icons.Rounded.VisibilityOff, contentDescription = null, tint = pal.blacklistBadgeFg, modifier = Modifier.size(13.dp))
            Spacer(Modifier.width(4.dp))
            Text(
              text = if (extra > 0) "$first +$extra" else first,
              color = pal.blacklistBadgeFg,
              fontSize = 11.sp,
              fontWeight = FontWeight.SemiBold,
              maxLines = 1,
              overflow = TextOverflow.Ellipsis,
            )
          }
        }
        Spacer(Modifier.weight(1f))
        IconButton(onClick = { sheetMode = ViewerSheetMode.TAGS }, modifier = Modifier.size(36.dp)) {
          Icon(Icons.Rounded.Tag, contentDescription = "Tags & Blacklist", tint = pal.text, modifier = Modifier.size(20.dp))
        }
        IconButton(onClick = { sheetMode = ViewerSheetMode.DETAILS }, modifier = Modifier.size(36.dp)) {
          Icon(Icons.Rounded.Info, contentDescription = "Details", tint = pal.text, modifier = Modifier.size(20.dp))
        }
        IconButton(
          onClick = {
            val url = "https://e621.net/posts/${currentPost.id}"
            val share = Intent(Intent.ACTION_SEND).apply {
              type = "text/plain"
              putExtra(Intent.EXTRA_TEXT, url)
            }
            context.startActivity(Intent.createChooser(share, "Share post #${currentPost.id}"))
          },
          modifier = Modifier.size(36.dp),
        ) {
          Icon(Icons.Rounded.Share, contentDescription = "Share", tint = pal.text, modifier = Modifier.size(19.dp))
        }
      }

      // Bottom glass action bar
      Row(
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(4.dp),
        modifier = Modifier
          .align(Alignment.BottomCenter)
          .navigationBarsPadding()
          .padding(horizontal = 14.dp, vertical = 12.dp)
          .height(50.dp)
          .clip(RoundedCornerShape(25.dp))
          .background(pal.glassFill)
          .border(1.dp, pal.glassBorder, RoundedCornerShape(25.dp))
          .padding(horizontal = 8.dp),
      ) {
        IconButton(onClick = { viewModel.toggleUpvote(currentPost.id) }, modifier = Modifier.size(40.dp)) {
          Icon(
            Icons.Rounded.ArrowUpward,
            contentDescription = "Upvote",
            tint = if (currentPost.vote == 1) pal.accent else pal.text,
          )
        }
        IconButton(onClick = { viewModel.toggleFavorite(currentPost.id) }, modifier = Modifier.size(40.dp)) {
          Icon(
            if (currentPost.isFavorited) Icons.Rounded.Favorite else Icons.Rounded.FavoriteBorder,
            contentDescription = "Favorite",
            tint = if (currentPost.isFavorited) pal.accent else pal.text,
          )
        }
        IconButton(onClick = { viewModel.downloadPost(currentPost, combinedSavePlus = false) }, modifier = Modifier.size(40.dp)) {
          Icon(Icons.Rounded.Download, contentDescription = "Download", tint = pal.text)
        }
        IconButton(
          onClick = {
            val uri = Uri.parse("https://e621.net/posts/${currentPost.id}")
            context.startActivity(Intent(Intent.ACTION_VIEW, uri))
          },
          modifier = Modifier.size(40.dp),
        ) {
          Icon(Icons.Rounded.OpenInBrowser, contentDescription = "Open in browser", tint = pal.text, modifier = Modifier.size(20.dp))
        }
        Spacer(Modifier.width(4.dp))
        Box(
          contentAlignment = Alignment.Center,
          modifier = Modifier
            .height(34.dp)
            .clip(RoundedCornerShape(17.dp))
            .background(pal.accentFill)
            .border(1.dp, pal.accentBorder, RoundedCornerShape(17.dp))
            .clickable { viewModel.downloadPost(currentPost, combinedSavePlus = true) }
            .padding(horizontal = 14.dp),
        ) {
          Text("Save +", color = pal.accent, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
        }
      }
    }
  }

  if (sheetMode != ViewerSheetMode.NONE) {
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    ModalBottomSheet(
      onDismissRequest = { sheetMode = ViewerSheetMode.NONE },
      sheetState = sheetState,
      containerColor = pal.popoverFill,
      contentColor = pal.text,
    ) {
      val detail = state.postDetails[currentPost.id]
      if (sheetMode == ViewerSheetMode.TAGS) {
        TagsSheetContent(
          post = currentPost,
          detail = detail,
          loading = state.loadingDetailId == currentPost.id,
          bypassedRules = currentSlot.bypassedBlacklistRules,
          blacklistPaused = state.settings.blacklistPaused,
          blacklistRules = state.blacklistRules,
          signedIn = state.profile != null,
          onSearchTag = { tag ->
            sheetMode = ViewerSheetMode.NONE
            viewModel.searchTag(tag)
          },
          onToggleBlacklistTag = { tag -> viewModel.toggleTagInBlacklist(tag) },
        )
      } else {
        DetailsSheetContent(
          post = currentPost,
          detail = detail,
          onSearchTag = { tag ->
            sheetMode = ViewerSheetMode.NONE
            viewModel.searchTag(tag)
          },
        )
      }
    }
  }
}

@Composable
private fun ZoomableImagePage(
  post: Post,
  onZoomChanged: (Float) -> Unit,
  onSingleTap: () -> Unit,
) {
  var scale by remember(post.id) { mutableFloatStateOf(1f) }
  var offset by remember(post.id) { mutableStateOf(Offset.Zero) }
  val imageUrl = remember(post.id) { post.fileUrl.ifEmpty { post.bestSampleUrl } }

  Box(
    contentAlignment = Alignment.Center,
    modifier = Modifier
      .fillMaxSize()
      .pointerInput(post.id) {
        detectTapGestures(
          onTap = { onSingleTap() },
          onDoubleTap = {
            if (scale > 1.05f) {
              scale = 1f
              offset = Offset.Zero
            } else {
              scale = 2.5f
            }
            onZoomChanged(scale)
          },
        )
      }
      .pointerInput(post.id) {
        detectTransformGestures { _, pan, zoom, _ ->
          val next = (scale * zoom).coerceIn(1f, 6f)
          scale = next
          offset = if (next <= 1.01f) {
            Offset.Zero
          } else {
            val maxX = size.width * (next - 1f) * 0.5f
            val maxY = size.height * (next - 1f) * 0.5f
            Offset(
              x = (offset.x + pan.x).coerceIn(-maxX, maxX),
              y = (offset.y + pan.y).coerceIn(-maxY, maxY),
            )
          }
          onZoomChanged(scale)
        }
      },
  ) {
    AsyncImage(
      model = imageUrl,
      contentDescription = "Post #${post.id}",
      contentScale = ContentScale.Fit,
      modifier = Modifier
        .fillMaxSize()
        .graphicsLayer {
          scaleX = scale
          scaleY = scale
          translationX = offset.x
          translationY = offset.y
        },
    )
  }
}

@androidx.annotation.OptIn(UnstableApi::class)
@Composable
private fun VideoMediaPage(
  post: Post,
  active: Boolean,
  onToggleChrome: () -> Unit,
) {
  val context = LocalContext.current
  val app = context.applicationContext as LibfurryApp
  val videoUrl = post.fileUrl.ifEmpty { post.bestSampleUrl }

  val exoPlayer = remember(post.id) {
    val dsFactory = OkHttpDataSource.Factory(app.mediaOkHttpClient)
    ExoPlayer.Builder(context)
      .setMediaSourceFactory(DefaultMediaSourceFactory(dsFactory))
      .build()
      .apply {
        repeatMode = Player.REPEAT_MODE_ONE
        if (app.networkPolicy.isAllowedMediaUrl(videoUrl)) {
          setMediaItem(MediaItem.fromUri(videoUrl))
          prepare()
        }
      }
  }

  LaunchedEffect(active) {
    exoPlayer.playWhenReady = active
  }

  DisposableEffect(exoPlayer) {
    onDispose { exoPlayer.release() }
  }

  Box(
    modifier = Modifier
      .fillMaxSize()
      .statusBarsPadding()
      .navigationBarsPadding()
      .padding(top = 64.dp, bottom = 74.dp),
    contentAlignment = Alignment.Center,
  ) {
    AndroidView(
      factory = { ctx ->
        PlayerView(ctx).apply {
          player = exoPlayer
          useController = true
          setShowNextButton(false)
          setShowPreviousButton(false)
          setShowBuffering(PlayerView.SHOW_BUFFERING_WHEN_PLAYING)
        }
      },
      modifier = Modifier.fillMaxSize(),
    )
  }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun TagsSheetContent(
  post: Post,
  detail: PostDetail?,
  loading: Boolean,
  bypassedRules: List<String>,
  blacklistPaused: Boolean,
  blacklistRules: List<so.avx.libfurry.core.BlacklistRule>,
  signedIn: Boolean,
  onSearchTag: (String) -> Unit,
  onToggleBlacklistTag: (String) -> Unit,
) {
  val pal = LocalLibfurryPalette.current
  val activeRuleSet = remember(blacklistRules) {
    blacklistRules.filter { it.enabled }.map { it.text.trim().lowercase() }.toSet()
  }
  val inactiveRuleSet = remember(blacklistRules, blacklistPaused) {
    blacklistRules
      .filter { blacklistPaused || !it.enabled }
      .map { it.text.trim().lowercase() }
      .toSet()
  }

  Column(
    modifier = Modifier
      .fillMaxWidth()
      .verticalScroll(rememberScrollState())
      .navigationBarsPadding()
      .padding(horizontal = 16.dp, vertical = 8.dp),
  ) {
    Text("Tags & Blacklist", color = pal.text, fontSize = 16.sp, fontWeight = FontWeight.SemiBold)
    Spacer(Modifier.height(10.dp))

    if (bypassedRules.isNotEmpty()) {
      val header = if (blacklistPaused) "Blacklist paused — matched:" else "Disabled blacklist — matched:"
      Column(
        modifier = Modifier
          .fillMaxWidth()
          .clip(RoundedCornerShape(12.dp))
          .background(pal.blacklistBadgeBg)
          .border(1.dp, pal.blacklistWarnRing, RoundedCornerShape(12.dp))
          .padding(10.dp),
      ) {
        Text(header, color = pal.blacklistBadgeFg, fontSize = 12.sp, fontWeight = FontWeight.SemiBold)
        Spacer(Modifier.height(2.dp))
        Text(bypassedRules.joinToString(", "), color = pal.blacklistBadgeFg, fontSize = 12.sp)
      }
      Spacer(Modifier.height(12.dp))
    }

    val pools = detail?.pools?.takeIf { it.isNotEmpty() } ?: SearchLogic.parsePoolIds(post.pools)
    if (pools.isNotEmpty()) {
      Text("Pools", color = pal.muted, fontSize = 12.sp, fontWeight = FontWeight.Medium)
      Spacer(Modifier.height(6.dp))
      FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        pools.forEach { pid ->
          Box(
            modifier = Modifier
              .clip(RoundedCornerShape(10.dp))
              .background(pal.hoverFill)
              .clickable { onSearchTag("pool:$pid") }
              .padding(horizontal = 10.dp, vertical = 6.dp),
          ) {
            Text("#$pid", color = pal.accent, fontSize = 12.sp, fontWeight = FontWeight.Medium)
          }
        }
      }
      Spacer(Modifier.height(12.dp))
    }

    if (detail == null && loading) {
      Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(vertical = 12.dp)) {
        CircularProgressIndicator(color = pal.accent, strokeWidth = 2.dp, modifier = Modifier.size(16.dp))
        Spacer(Modifier.width(10.dp))
        Text("Loading tags…", color = pal.muted, fontSize = 13.sp)
      }
    } else {
      val categories = detail?.tagsByCategory?.takeIf { it.isNotEmpty() }
        ?: mapOf("tags" to post.tags.split(' ').filter { it.isNotBlank() })
      val order = listOf("artist", "copyright", "character", "species", "general", "meta", "tags")
      order.forEach { cat ->
        val list = categories[cat].orEmpty()
        if (list.isEmpty()) return@forEach
        Text(cat.replaceFirstChar { it.uppercase() }, color = pal.muted, fontSize = 12.sp, fontWeight = FontWeight.Medium)
        Spacer(Modifier.height(6.dp))
        FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
          list.forEach { tag ->
            val key = tag.lowercase()
            val blocked = key in activeRuleSet
            val matchedInactive = key in inactiveRuleSet
            Row(
              verticalAlignment = Alignment.CenterVertically,
              modifier = Modifier
                .clip(RoundedCornerShape(10.dp))
                .background(if (matchedInactive) pal.blacklistWarnTint else pal.hoverFill)
                .border(
                  1.dp,
                  if (matchedInactive) pal.blacklistWarnRing else pal.glassBorder,
                  RoundedCornerShape(10.dp),
                )
                .clickable { onSearchTag(tag) }
                .padding(start = 9.dp, end = if (signedIn) 4.dp else 9.dp, top = 5.dp, bottom = 5.dp),
            ) {
              Text(
                text = tag,
                color = if (matchedInactive) pal.blacklistBadgeFg else pal.text,
                fontSize = 12.sp,
              )
              if (signedIn) {
                Spacer(Modifier.width(4.dp))
                Box(
                  contentAlignment = Alignment.Center,
                  modifier = Modifier
                    .size(22.dp)
                    .clip(RoundedCornerShape(6.dp))
                    .background(if (blocked) pal.accentFill else pal.glassFill)
                    .clickable { onToggleBlacklistTag(tag) },
                ) {
                  Icon(
                    if (blocked) Icons.Rounded.Remove else Icons.Rounded.Add,
                    contentDescription = if (blocked) "Remove from blacklist" else "Add to blacklist",
                    tint = pal.text,
                    modifier = Modifier.size(14.dp),
                  )
                }
              }
            }
          }
        }
        Spacer(Modifier.height(12.dp))
      }
    }
    Spacer(Modifier.height(16.dp))
  }
}

@Composable
private fun DetailsSheetContent(
  post: Post,
  detail: PostDetail?,
  onSearchTag: (String) -> Unit,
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
    Text("Post #${post.id}", color = pal.text, fontSize = 16.sp, fontWeight = FontWeight.SemiBold)
    Spacer(Modifier.height(12.dp))

    val sizeMb = if (post.size > 0) String.format(java.util.Locale.US, "%.2f MiB", post.size / (1024.0 * 1024.0)) else "—"
    val ratingText = when (post.rating) {
      "s" -> "Safe"
      "q" -> "Questionable"
      "e" -> "Explicit"
      else -> post.rating.uppercase()
    }
    DetailRow("Dimensions", "${post.width} × ${post.height} (${post.fileExt.uppercase()})")
    DetailRow("File size", sizeMb)
    DetailRow("Rating", ratingText)
    DetailRow("Score", "${detail?.score ?: post.score} · ♥ ${detail?.favCount ?: post.favCount}")
    if ((detail?.uploader ?: post.uploader).isNotBlank()) {
      val up = detail?.uploader?.ifBlank { post.uploader } ?: post.uploader
      DetailRow("Uploader", up, onClick = { onSearchTag("user:$up") })
    }
    if (!detail?.createdAt.isNullOrBlank()) {
      DetailRow("Uploaded", detail!!.createdAt.take(10))
    }

    val sources = detail?.sources.orEmpty()
    if (sources.isNotEmpty()) {
      Spacer(Modifier.height(12.dp))
      Text("Sources", color = pal.muted, fontSize = 12.sp, fontWeight = FontWeight.Medium)
      Spacer(Modifier.height(6.dp))
      sources.forEach { src ->
        Text(
          text = src,
          color = pal.accent,
          fontSize = 12.sp,
          modifier = Modifier
            .fillMaxWidth()
            .clickable {
              if (src.startsWith("https://") || src.startsWith("http://")) {
                context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(src)))
              }
            }
            .padding(vertical = 4.dp),
        )
      }
    }
    Spacer(Modifier.height(20.dp))
  }
}

@Composable
private fun DetailRow(label: String, value: String, onClick: (() -> Unit)? = null) {
  val pal = LocalLibfurryPalette.current
  Row(
    verticalAlignment = Alignment.CenterVertically,
    modifier = Modifier
      .fillMaxWidth()
      .let { if (onClick != null) it.clickable(onClick = onClick) else it }
      .padding(vertical = 7.dp),
  ) {
    Text(label, color = pal.muted, fontSize = 13.sp, modifier = Modifier.weight(1f))
    Text(value, color = if (onClick != null) pal.accent else pal.text, fontSize = 13.sp, fontWeight = FontWeight.Medium)
  }
}
