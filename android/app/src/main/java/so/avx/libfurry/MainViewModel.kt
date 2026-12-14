package so.avx.libfurry

import android.app.Application
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import so.avx.libfurry.core.AppSettings
import so.avx.libfurry.core.AppStorage
import so.avx.libfurry.core.BlacklistRule
import so.avx.libfurry.core.CompiledBlacklist
import so.avx.libfurry.core.Credentials
import so.avx.libfurry.core.DEFAULT_SEARCH_QUERY
import so.avx.libfurry.core.DownloadJob
import so.avx.libfurry.core.DownloadStatus
import so.avx.libfurry.core.E621Client
import so.avx.libfurry.core.GallerySlot
import so.avx.libfurry.core.GridStyle
import so.avx.libfurry.core.MAX_COLUMNS
import so.avx.libfurry.core.MIN_COLUMNS
import so.avx.libfurry.core.MediaDownloader
import so.avx.libfurry.core.Post
import so.avx.libfurry.core.PostDetail
import so.avx.libfurry.core.Profile
import so.avx.libfurry.core.RatingFilter
import so.avx.libfurry.core.ReleaseUpdateInfo
import so.avx.libfurry.core.SearchLogic
import so.avx.libfurry.core.TagSuggestion
import so.avx.libfurry.core.ThemeMode
import so.avx.libfurry.core.UpdateChecker
import so.avx.libfurry.core.WatchedTag
import so.avx.libfurry.core.disabledBlacklistTexts
import so.avx.libfurry.core.parseBlacklist
import so.avx.libfurry.core.serializeActiveBlacklist
import java.util.UUID
import java.util.concurrent.atomic.AtomicLong

enum class ActiveSheet { NONE, BLACKLIST, ACCOUNT, SETTINGS }

data class MainUiState(
  val settings: AppSettings = AppSettings(),
  val draftQuery: String = "",
  val submittedQuery: String = DEFAULT_SEARCH_QUERY,
  val suggestions: List<TagSuggestion> = emptyList(),
  val slots: List<GallerySlot> = emptyList(),
  val loading: Boolean = true,
  val loadingMore: Boolean = false,
  val hasNextPage: Boolean = false,
  val error: String = "",
  val hiddenByBlacklistCount: Int = 0,
  val hiddenByReactedCount: Int = 0,
  val profile: Profile? = null,
  val accountBusy: Boolean = false,
  val accountError: String = "",
  val blacklistRules: List<BlacklistRule> = emptyList(),
  val blacklistSyncStatus: String = "",
  val openPostId: Long? = null,
  val postDetails: Map<Long, PostDetail> = emptyMap(),
  val loadingDetailId: Long? = null,
  val detailError: String = "",
  val activeSheet: ActiveSheet = ActiveSheet.NONE,
  val downloads: List<DownloadJob> = emptyList(),
  val updateInfo: ReleaseUpdateInfo? = null,
  val checkingUpdates: Boolean = false,
  val toastMessage: String? = null,
) {
  val hasInactiveBlacklistRules: Boolean
    get() = settings.blacklistPaused || blacklistRules.any { !it.enabled }
}

class MainViewModel(application: Application) : AndroidViewModel(application) {
  private val app = application as LibfurryApp
  private val storage = AppStorage(application)
  val api = E621Client(policy = app.networkPolicy, appVersion = BuildConfig.APP_VERSION)
  private val downloader = MediaDownloader(
    context = application,
    client = app.mediaOkHttpClient,
    policy = app.networkPolicy,
    userAgent = api.userAgent,
  )

  private val _state = MutableStateFlow(MainUiState(settings = storage.loadSettings()))
  val state: StateFlow<MainUiState> = _state.asStateFlow()

  private val rawLoadedPosts = ArrayList<Post>()
  private val seenRawIds = HashSet<Long>()
  private var nextCursor: String = ""
  private var compiledActive: CompiledBlacklist = CompiledBlacklist.EMPTY
  private var compiledInactive: CompiledBlacklist = CompiledBlacklist.EMPTY
  private var consecutiveEmptyPages = 0

  private val searchGen = AtomicLong(0L)
  private val accountRevision = AtomicLong(1L)
  private val credentialGen = AtomicLong(1L)
  private val settingsWriteGen = AtomicLong(0L)
  private val settingsWriteMutex = Mutex()

  private var searchJob: Job? = null
  private var nextPageJob: Job? = null
  private var autocompleteJob: Job? = null
  private var blacklistSyncJob: Job? = null
  private var toastJob: Job? = null

  init {
    restoreAccountAndBoot()
  }

  private fun restoreAccountAndBoot() {
    val savedCreds = storage.loadCredentials()
    if (savedCreds != null) {
      val rev = accountRevision.get()
      val gen = credentialGen.get()
      api.setCredentials(savedCreds)
      _state.update { it.copy(accountBusy = true) }
      viewModelScope.launch {
        val res = api.validateCredentials(savedCreds)
        if (rev != accountRevision.get() || gen != credentialGen.get()) return@launch
        res.onSuccess { profile ->
          val rules = parseBlacklist(profile.blacklistedTags, _state.value.settings.disabledBlacklist)
          _state.update {
            it.copy(
              profile = profile,
              accountBusy = false,
              accountError = "",
              blacklistRules = rules,
            )
          }
          recompileAndRebuildSlots()
        }.onFailure { err ->
          _state.update {
            it.copy(
              accountBusy = false,
              accountError = err.message ?: "Could not verify saved account",
            )
          }
        }
      }
    }
    startSearch(queryInput = "", saveHistory = false)
    if (_state.value.settings.autoCheckUpdates) {
      checkForUpdates(silent = true)
    }
  }

  fun showToast(message: String) {
    toastJob?.cancel()
    _state.update { it.copy(toastMessage = message) }
    toastJob = viewModelScope.launch {
      delay(2600L)
      _state.update { it.copy(toastMessage = null) }
    }
  }

  fun openSheet(sheet: ActiveSheet) {
    _state.update { it.copy(activeSheet = sheet) }
  }

  fun closeSheet() {
    _state.update { it.copy(activeSheet = ActiveSheet.NONE) }
  }

  fun onDraftQueryChanged(value: String) {
    _state.update { it.copy(draftQuery = value) }
    autocompleteJob?.cancel()
    val token = value.substringAfterLast(' ').trimStart('-', '~').trim()
    if (token.length < 2 || ':' in token) {
      _state.update { it.copy(suggestions = emptyList()) }
      return
    }
    autocompleteJob = viewModelScope.launch {
      delay(220L)
      val res = api.autocomplete(token)
      res.onSuccess { list ->
        _state.update { it.copy(suggestions = list.take(8)) }
      }
    }
  }

  fun applySuggestion(tag: String) {
    val cur = _state.value.draftQuery
    val lastSpace = cur.lastIndexOf(' ')
    val prefix = if (lastSpace >= 0) cur.substring(0, lastSpace + 1) else ""
    val oldTok = if (lastSpace >= 0) cur.substring(lastSpace + 1) else cur
    val mod = oldTok.takeWhile { it == '-' || it == '~' }
    val updated = "$prefix$mod$tag "
    _state.update { it.copy(draftQuery = updated, suggestions = emptyList()) }
  }

  fun submitSearch(queryInput: String = _state.value.draftQuery) {
    _state.update { it.copy(draftQuery = queryInput, suggestions = emptyList()) }
    startSearch(queryInput, saveHistory = true)
  }

  fun searchTag(tag: String) {
    _state.update { it.copy(openPostId = null, draftQuery = tag, suggestions = emptyList(), activeSheet = ActiveSheet.NONE) }
    startSearch(tag, saveHistory = true)
  }

  fun refreshSearch() {
    startSearch(_state.value.draftQuery, saveHistory = false)
  }

  private fun startSearch(queryInput: String, saveHistory: Boolean) {
    searchJob?.cancel()
    nextPageJob?.cancel()
    val gen = searchGen.incrementAndGet()
    val effectiveQuery = SearchLogic.composeSearchQuery(queryInput, _state.value.settings.ratingFilter)
    if (saveHistory && queryInput.trim().isNotEmpty()) {
      val trimmed = queryInput.trim()
      val nextHist = (listOf(trimmed) + _state.value.settings.history.filterNot { it.equals(trimmed, ignoreCase = true) }).take(25)
      updateSettings { it.copy(history = nextHist) }
    }
    rawLoadedPosts.clear()
    seenRawIds.clear()
    nextCursor = ""
    consecutiveEmptyPages = 0
    _state.update {
      it.copy(
        submittedQuery = effectiveQuery,
        slots = emptyList(),
        loading = true,
        loadingMore = false,
        hasNextPage = false,
        error = "",
        hiddenByBlacklistCount = 0,
        hiddenByReactedCount = 0,
      )
    }

    searchJob = viewModelScope.launch {
      val res = api.search(effectiveQuery, "")
      if (gen != searchGen.get()) return@launch
      res.onSuccess { posts ->
        val filtered = SearchLogic.filterSearchPosts(posts, compiledActive, effectiveQuery, seenRawIds)
        rawLoadedPosts.addAll(posts)
        nextCursor = SearchLogic.cursorAfter(effectiveQuery, "", posts).orEmpty()
        val builtSlots = buildSlots(filtered.visible)
        _state.update {
          it.copy(
            slots = builtSlots,
            loading = false,
            hasNextPage = nextCursor.isNotEmpty(),
            error = "",
            hiddenByBlacklistCount = filtered.blacklistedCount,
            hiddenByReactedCount = filtered.reactedHiddenCount,
          )
        }
        if (builtSlots.isEmpty() && nextCursor.isNotEmpty() && consecutiveEmptyPages < 3) {
          consecutiveEmptyPages++
          loadNextPage()
        }
      }.onFailure { err ->
        _state.update {
          it.copy(
            loading = false,
            error = err.message ?: "Could not load posts",
          )
        }
      }
    }
  }

  fun loadNextPage() {
    val cur = _state.value
    if (cur.loading || cur.loadingMore || !cur.hasNextPage || nextCursor.isEmpty()) return
    val gen = searchGen.get()
    val query = cur.submittedQuery
    val cursor = nextCursor
    _state.update { it.copy(loadingMore = true) }
    nextPageJob = viewModelScope.launch {
      val res = api.search(query, cursor)
      if (gen != searchGen.get()) return@launch
      res.onSuccess { posts ->
        val filtered = SearchLogic.filterSearchPosts(posts, compiledActive, query, seenRawIds)
        rawLoadedPosts.addAll(posts)
        nextCursor = SearchLogic.cursorAfter(query, cursor, posts).orEmpty()
        val addedSlots = buildSlots(filtered.visible)
        if (addedSlots.isEmpty()) consecutiveEmptyPages++ else consecutiveEmptyPages = 0
        _state.update {
          it.copy(
            slots = it.slots + addedSlots,
            loadingMore = false,
            hasNextPage = nextCursor.isNotEmpty(),
            hiddenByBlacklistCount = it.hiddenByBlacklistCount + filtered.blacklistedCount,
            hiddenByReactedCount = it.hiddenByReactedCount + filtered.reactedHiddenCount,
          )
        }
        if (addedSlots.isEmpty() && nextCursor.isNotEmpty() && consecutiveEmptyPages < 3) {
          loadNextPage()
        }
      }.onFailure { err ->
        _state.update { it.copy(loadingMore = false) }
        showToast(err.message ?: "Could not load next page")
      }
    }
  }

  private fun buildSlots(visiblePosts: List<Post>): List<GallerySlot> {
    return visiblePosts.map { post ->
      val bypassed = if (compiledInactive.isEmpty) emptyList() else compiledInactive.matchingRules(post)
      GallerySlot(post = post, bypassedBlacklistRules = bypassed)
    }
  }

  private fun recompileAndRebuildSlots() {
    val cur = _state.value
    compiledActive = if (cur.settings.blacklistPaused) CompiledBlacklist.EMPTY else CompiledBlacklist.compile(cur.blacklistRules)
    compiledInactive = CompiledBlacklist.compileInactive(cur.blacklistRules, cur.settings.blacklistPaused)

    val seen = HashSet<Long>()
    val filtered = SearchLogic.filterSearchPosts(rawLoadedPosts, compiledActive, cur.submittedQuery, seen)
    val rebuilt = buildSlots(filtered.visible)
    _state.update {
      it.copy(
        slots = rebuilt,
        hiddenByBlacklistCount = filtered.blacklistedCount,
        hiddenByReactedCount = filtered.reactedHiddenCount,
      )
    }
  }

  // --- Blacklist ---

  fun setBlacklistPaused(paused: Boolean) {
    if (_state.value.settings.blacklistPaused == paused) return
    updateSettings { it.copy(blacklistPaused = paused) }
    recompileAndRebuildSlots()
    showToast(if (paused) "Blacklist paused" else "Blacklist enabled")
  }

  fun toggleBlacklistRule(ruleText: String) {
    val next = _state.value.blacklistRules.map {
      if (it.text.equals(ruleText, ignoreCase = true)) it.copy(enabled = !it.enabled) else it
    }
    mutateBlacklist(next)
  }

  fun addBlacklistRule(raw: String) {
    val trimmed = raw.trim()
    if (trimmed.isEmpty()) return
    val existing = _state.value.blacklistRules
    if (existing.any { it.text.equals(trimmed, ignoreCase = true) }) {
      val next = existing.map {
        if (it.text.equals(trimmed, ignoreCase = true)) it.copy(enabled = true) else it
      }
      mutateBlacklist(next)
      return
    }
    mutateBlacklist(existing + BlacklistRule(trimmed, enabled = true))
  }

  fun removeBlacklistRule(ruleText: String) {
    val next = _state.value.blacklistRules.filterNot { it.text.equals(ruleText, ignoreCase = true) }
    mutateBlacklist(next)
  }

  fun toggleTagInBlacklist(tag: String) {
    val key = tag.trim().lowercase()
    val existing = _state.value.blacklistRules.find { it.text.trim().lowercase() == key }
    if (existing != null && existing.enabled) {
      removeBlacklistRule(existing.text)
      showToast("Removed $tag from blacklist")
    } else if (existing != null) {
      toggleBlacklistRule(existing.text)
      showToast("Enabled $tag in blacklist")
    } else {
      addBlacklistRule(tag)
      showToast("Added $tag to blacklist")
    }
  }

  private fun mutateBlacklist(nextRules: List<BlacklistRule>) {
    _state.update { it.copy(blacklistRules = nextRules, blacklistSyncStatus = if (it.profile != null) "Syncing…" else "") }
    updateSettings { it.copy(disabledBlacklist = disabledBlacklistTexts(nextRules)) }
    recompileAndRebuildSlots()

    val prof = _state.value.profile ?: return
    val rev = accountRevision.get()
    blacklistSyncJob?.cancel()
    blacklistSyncJob = viewModelScope.launch {
      delay(450L)
      if (rev != accountRevision.get()) return@launch
      val res = api.updateBlacklist(prof.id, serializeActiveBlacklist(nextRules))
      if (rev != accountRevision.get()) return@launch
      res.onSuccess {
        _state.update { it.copy(blacklistSyncStatus = "Synced") }
      }.onFailure { err ->
        _state.update { it.copy(blacklistSyncStatus = err.message ?: "Sync failed") }
      }
    }
  }

  // --- Account ---

  fun signIn(username: String, apiKey: String) {
    val creds = Credentials(username.trim(), apiKey.trim())
    if (!creds.isValid) {
      _state.update { it.copy(accountError = "Username and API key are required") }
      return
    }
    val startGen = credentialGen.get()
    _state.update { it.copy(accountBusy = true, accountError = "") }
    viewModelScope.launch {
      val res = api.validateCredentials(creds)
      if (startGen != credentialGen.get()) return@launch
      res.onSuccess { profile ->
        credentialGen.incrementAndGet()
        accountRevision.incrementAndGet()
        storage.saveCredentials(creds)
        api.setCredentials(creds)
        val rules = parseBlacklist(profile.blacklistedTags, _state.value.settings.disabledBlacklist)
        _state.update {
          it.copy(
            profile = profile,
            accountBusy = false,
            accountError = "",
            blacklistRules = rules,
            activeSheet = ActiveSheet.NONE,
          )
        }
        recompileAndRebuildSlots()
        showToast("Signed in as ${profile.name}")
        refreshSearch()
      }.onFailure { err ->
        _state.update {
          it.copy(
            accountBusy = false,
            accountError = err.message ?: "Sign in failed",
          )
        }
      }
    }
  }

  fun signOut() {
    credentialGen.incrementAndGet()
    accountRevision.incrementAndGet()
    blacklistSyncJob?.cancel()
    storage.clearCredentials()
    api.setCredentials(null)
    _state.update {
      it.copy(
        profile = null,
        accountBusy = false,
        accountError = "",
        blacklistRules = emptyList(),
        blacklistSyncStatus = "",
        activeSheet = ActiveSheet.NONE,
      )
    }
    recompileAndRebuildSlots()
    showToast("Signed out")
    refreshSearch()
  }

  // --- Viewer & Post Actions ---

  fun openViewer(postId: Long) {
    _state.update { it.copy(openPostId = postId, detailError = "") }
    loadPostDetail(postId)
  }

  fun closeViewer() {
    _state.update { it.copy(openPostId = null) }
  }

  fun loadPostDetail(postId: Long) {
    if (_state.value.postDetails.containsKey(postId)) return
    _state.update { it.copy(loadingDetailId = postId, detailError = "") }
    viewModelScope.launch {
      val res = api.postDetail(postId)
      res.onSuccess { detail ->
        _state.update {
          val next = it.postDetails.toMutableMap().apply { put(postId, detail) }
          it.copy(
            postDetails = next,
            loadingDetailId = if (it.loadingDetailId == postId) null else it.loadingDetailId,
          )
        }
      }.onFailure { err ->
        _state.update {
          it.copy(
            loadingDetailId = if (it.loadingDetailId == postId) null else it.loadingDetailId,
            detailError = err.message ?: "Could not load details",
          )
        }
      }
    }
  }

  fun toggleUpvote(postId: Long) {
    if (_state.value.profile == null) {
      openSheet(ActiveSheet.ACCOUNT)
      return
    }
    val rev = accountRevision.get()
    viewModelScope.launch {
      val res = api.votePost(postId, 1)
      if (rev != accountRevision.get()) return@launch
      res.onSuccess { ourScore ->
        applyLocalReaction(postId, vote = ourScore, isFavorited = null)
        showToast(if (ourScore == 1) "Upvoted #$postId" else "Removed upvote")
      }.onFailure { err ->
        showToast(err.message ?: "Upvote failed")
      }
    }
  }

  fun toggleFavorite(postId: Long) {
    if (_state.value.profile == null) {
      openSheet(ActiveSheet.ACCOUNT)
      return
    }
    val curPost = _state.value.slots.find { it.post.id == postId }?.post ?: return
    val targetFav = !curPost.isFavorited
    val rev = accountRevision.get()
    viewModelScope.launch {
      val res = api.favoritePost(postId, targetFav)
      if (rev != accountRevision.get()) return@launch
      res.onSuccess {
        applyLocalReaction(postId, vote = null, isFavorited = targetFav)
        showToast(if (targetFav) "Favorited #$postId" else "Unfavorited #$postId")
      }.onFailure { err ->
        showToast(err.message ?: "Favorite failed")
      }
    }
  }

  fun downloadPost(post: Post, combinedSavePlus: Boolean = false) {
    if (combinedSavePlus && _state.value.profile == null) {
      openSheet(ActiveSheet.ACCOUNT)
      return
    }
    val jobId = UUID.randomUUID().toString()
    val rev = accountRevision.get()
    val job = DownloadJob(id = jobId, postId = post.id, combined = combinedSavePlus, status = DownloadStatus.RUNNING)
    _state.update { it.copy(downloads = (listOf(job) + it.downloads).take(30)) }

    viewModelScope.launch {
      val dlRes = downloader.downloadPost(post) { received, total ->
        val frac = if (total > 0L) (received.toFloat() / total.toFloat()).coerceIn(0f, 1f) else 0f
        updateDownloadJob(jobId) { it.copy(receivedBytes = received, totalBytes = total, fraction = frac) }
      }
      val outcomes = ArrayList<String>()
      dlRes.onSuccess { fileName ->
        outcomes.add("Saved $fileName")
        updateDownloadJob(jobId) { it.copy(status = DownloadStatus.COMPLETE, fraction = 1f, message = fileName) }
      }.onFailure { err ->
        val msg = err.message ?: "Download failed"
        outcomes.add("Download failed: $msg")
        updateDownloadJob(jobId) { it.copy(status = DownloadStatus.FAILED, message = msg) }
      }

      if (combinedSavePlus && rev == accountRevision.get() && _state.value.profile != null) {
        if (post.vote != 1) {
          api.votePost(post.id, 1).onSuccess { sc ->
            if (rev == accountRevision.get()) applyLocalReaction(post.id, vote = sc, isFavorited = null)
          }.onFailure { outcomes.add("Upvote failed") }
        }
        if (!post.isFavorited) {
          api.favoritePost(post.id, true).onSuccess {
            if (rev == accountRevision.get()) applyLocalReaction(post.id, vote = null, isFavorited = true)
          }.onFailure { outcomes.add("Favorite failed") }
        }
      }
      showToast(outcomes.joinToString(" · "))
    }
  }

  private fun updateDownloadJob(id: String, transform: (DownloadJob) -> DownloadJob) {
    _state.update { st ->
      st.copy(downloads = st.downloads.map { if (it.id == id) transform(it) else it })
    }
  }

  private fun applyLocalReaction(postId: Long, vote: Int?, isFavorited: Boolean?) {
    for (i in rawLoadedPosts.indices) {
      val p = rawLoadedPosts[i]
      if (p.id == postId) {
        rawLoadedPosts[i] = p.copy(
          vote = vote ?: p.vote,
          isFavorited = isFavorited ?: p.isFavorited,
        )
      }
    }
    _state.update { st ->
      st.copy(
        slots = st.slots.map { slot ->
          if (slot.post.id == postId) {
            val updated = slot.post.copy(
              vote = vote ?: slot.post.vote,
              isFavorited = isFavorited ?: slot.post.isFavorited,
            )
            val bypassed = if (compiledInactive.isEmpty) emptyList() else compiledInactive.matchingRules(updated)
            slot.copy(post = updated, bypassedBlacklistRules = bypassed)
          } else {
            slot
          }
        },
      )
    }
  }

  // --- Settings & Watchlist & Updates ---

  fun setColumns(columns: Int) {
    updateSettings { it.copy(columns = columns.coerceIn(MIN_COLUMNS, MAX_COLUMNS)) }
  }

  fun setGridStyle(style: GridStyle) {
    updateSettings { it.copy(gridStyle = style) }
  }

  fun setThemeMode(mode: ThemeMode) {
    updateSettings { it.copy(themeMode = mode) }
  }

  fun setRatingFilter(rating: RatingFilter) {
    if (_state.value.settings.ratingFilter == rating) return
    updateSettings { it.copy(ratingFilter = rating) }
    startSearch(_state.value.draftQuery, saveHistory = false)
  }

  fun addWatchedTag(tag: String) {
    val clean = tag.trim().lowercase()
    if (clean.isEmpty()) return
    if (_state.value.settings.watched.any { it.name.equals(clean, ignoreCase = true) }) return
    updateSettings { it.copy(watched = it.watched + WatchedTag(name = clean)) }
  }

  fun removeWatchedTag(tag: String) {
    updateSettings { it.copy(watched = it.watched.filterNot { w -> w.name.equals(tag, ignoreCase = true) }) }
  }

  fun clearHistory() {
    updateSettings { it.copy(history = emptyList()) }
  }

  fun checkForUpdates(silent: Boolean = false) {
    _state.update { it.copy(checkingUpdates = true) }
    viewModelScope.launch {
      val info = UpdateChecker.check(api.httpClient, BuildConfig.APP_VERSION, api.userAgent)
      _state.update { it.copy(checkingUpdates = false, updateInfo = info) }
      if (!silent) {
        showToast(if (info != null) "Update v${info.latestVersion} available" else "libfurry is up to date")
      }
    }
  }

  private fun updateSettings(transform: (AppSettings) -> AppSettings) {
    val next = transform(_state.value.settings)
    _state.update { it.copy(settings = next) }
    val gen = settingsWriteGen.incrementAndGet()
    viewModelScope.launch(Dispatchers.IO) {
      settingsWriteMutex.withLock {
        if (gen == settingsWriteGen.get()) {
          storage.saveSettings(next)
        }
      }
    }
  }
}
