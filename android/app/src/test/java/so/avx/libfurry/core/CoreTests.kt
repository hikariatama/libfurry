package so.avx.libfurry.core

import kotlinx.coroutines.test.runTest
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class CoreTests {

  @Test
  fun testNetworkPolicyAndRedirects() {
    val policy = NetworkPolicy()
    assertTrue(policy.isAllowedApiUrl("https://e621.net/posts.json".toHttpUrl()))
    assertFalse(policy.isAllowedApiUrl("http://e621.net/posts.json".toHttpUrl()))
    assertFalse(policy.isAllowedApiUrl("https://e621.net:8443/posts.json".toHttpUrl()))
    assertFalse(policy.isAllowedApiUrl("https://user@e621.net/posts.json".toHttpUrl()))
    assertFalse(policy.isAllowedApiUrl("https://evil.example/posts.json".toHttpUrl()))

    assertTrue(policy.isAllowedMediaUrl("https://static1.e621.net/data/ab/cd/x.png"))
    assertTrue(policy.isAllowedMediaUrl("https://e926.net/data/sample/x.jpg"))
    assertFalse(policy.isAllowedMediaUrl("https://static1.e621.net/posts/1"))
    assertFalse(policy.isAllowedMediaUrl("https://static1.e621.net/data/../posts/1"))
    assertFalse(policy.isAllowedMediaUrl("https://static1.e621.net/data/%2e%2e/posts/1"))
    assertFalse(policy.isAllowedMediaUrl("https://static1.e621.net/data/a%5cb.png"))
    assertFalse(policy.isAllowedMediaUrl("https://evil.com/data/x.png"))

    // Account mutations must never redirect.
    assertTrue(
      policy.validateRedirect("https://e621.net/favorites.json".toHttpUrl(), "/favorites.json", "POST", false, 0).isFailure,
    )
    assertTrue(
      policy.validateRedirect("https://e621.net/users/1.json".toHttpUrl(), "/users/1.json", "PATCH", false, 0).isFailure,
    )
    // Valid API GET redirect succeeds; cross-origin and max-hop redirects fail.
    val ok = policy.validateRedirect("https://e621.net/posts.json".toHttpUrl(), "/posts.json?page=2", "GET", false, 0)
    assertEquals("https://e621.net/posts.json?page=2", ok.getOrNull()?.toString())
    assertTrue(
      policy.validateRedirect("https://e621.net/posts.json".toHttpUrl(), "https://evil.net/posts.json", "GET", false, 0).isFailure,
    )
    assertTrue(
      policy.validateRedirect("https://e621.net/posts.json".toHttpUrl(), "/posts.json", "GET", false, NetworkPolicy.MAX_REDIRECTS).isFailure,
    )
    // Media redirect to non-e621 host fails.
    assertTrue(
      policy.validateRedirect("https://static1.e621.net/data/a.png".toHttpUrl(), "https://cdn.other.com/data/a.png", "GET", true, 0).isFailure,
    )
  }

  @Test
  fun testBlacklistEngineAndBypassHighlight() {
    val post = Post(
      id = 42,
      width = 1920,
      height = 1080,
      fileExt = "webp",
      tags = "fox red_fur gore_mild solo",
      pools = "101 202",
      rating = "q",
      score = -5,
      favCount = 12,
      size = 2L * 1024L * 1024L,
      uploaderId = 77,
      uploader = "ArtistOne",
      flags = "pending",
    )

    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("gore* # comment", true))).isAllowed(post))
    assertTrue(CompiledBlacklist.compile(listOf(BlacklistRule("gore* -solo", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("~wolf ~fox", true))).isAllowed(post))
    assertTrue(CompiledBlacklist.compile(listOf(BlacklistRule("~wolf ~cat", true))).isAllowed(post))
    assertTrue(CompiledBlacklist.compile(listOf(BlacklistRule("gore*", false))).isAllowed(post))

    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("rating:questionable", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("score:<0", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("width:1000..2000", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("filesize:>=2mb", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("user:artistone", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("user:!77", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("pool:202", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("status:pending", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("tagcount:4", true))).isAllowed(post))

    // webp is image, NOT animation; swf is not image.
    assertTrue(CompiledBlacklist.compile(listOf(BlacklistRule("type:animation", true))).isAllowed(post))
    assertFalse(CompiledBlacklist.compile(listOf(BlacklistRule("type:image", true))).isAllowed(post))
    assertTrue(CompiledBlacklist.compile(listOf(BlacklistRule("type:image", true))).isAllowed(post.copy(fileExt = "swf")))

    // Deduplication in parseBlacklist.
    val parsed = parseBlacklist("gore\nGORE\nferal\n", listOf("feral", "extra"))
    assertEquals(3, parsed.size)
    assertTrue(parsed[0].enabled)
    assertFalse(parsed[1].enabled)
    assertEquals("extra", parsed[2].text)
    assertFalse(parsed[2].enabled)

    // Inactive blacklist compilation for highlighting bypassed posts.
    val mixed = listOf(
      BlacklistRule("fox", enabled = true),
      BlacklistRule("gore*", enabled = false),
      BlacklistRule("rating:questionable", enabled = false),
      BlacklistRule("dragon", enabled = false),
    )
    assertEquals(
      listOf("gore*", "rating:questionable"),
      CompiledBlacklist.compileInactive(mixed, blacklistPaused = false).matchingRules(post),
    )
    assertEquals(
      listOf("fox", "gore*", "rating:questionable"),
      CompiledBlacklist.compileInactive(mixed, blacklistPaused = true).matchingRules(post),
    )
  }

  @Test
  fun testSearchLogicAndPagination() {
    assertEquals("order:hot", SearchLogic.composeSearchQuery("", RatingFilter.ALL))
    assertEquals("order:hot rating:s", SearchLogic.composeSearchQuery("", RatingFilter.SAFE))
    assertEquals("fox rating:e", SearchLogic.composeSearchQuery("fox rating:e", RatingFilter.SAFE))

    val longDraft = "a".repeat(1040)
    val composedLong = SearchLogic.composeSearchQuery(longDraft, RatingFilter.SAFE)
    assertTrue(composedLong.length <= 1000)
    assertTrue(composedLong.endsWith(" rating:s"))

    assertTrue(SearchLogic.requestsReactedPosts("fav:me fox"))
    assertFalse(SearchLogic.requestsReactedPosts("-fav:me fox"))
    assertFalse(SearchLogic.shouldDimReactedSlot(true, "fav:me"))
    assertTrue(SearchLogic.shouldDimReactedSlot(true, "order:hot"))

    val fullPage = List(SEARCH_PAGE_SIZE) { i -> Post(id = 5000L - i, previewUrl = "https://static1.e621.net/data/p.jpg") }
    assertEquals("b4841", SearchLogic.cursorAfter("fox", "", fullPage))
    assertNull(SearchLogic.cursorAfter("fox", "b4841", fullPage))
    assertEquals("2", SearchLogic.cursorAfter("order:hot", "", fullPage))
    assertNull(SearchLogic.cursorAfter("order:hot", "750", fullPage))
    assertNull(SearchLogic.cursorAfter("order:hot", "", fullPage.take(10)))
  }

  @Test
  fun testE621ClientMockServerAndMutationRedirectBlock() = runTest {
    val server = MockWebServer()
    server.start()
    try {
      // 1. Live e621 v2 thumbnail-mode bare JSON array response
      server.enqueue(
        MockResponse()
          .setResponseCode(200)
          .setBody(
            """[{"id":6920846,"width":1974,"height":2001,"md5":"8fcaca","file_ext":"jpg","size":196322,"duration":null,"preview_url":"https://static1.e621.net/data/preview/a.jpg","preview_webp":"https://static1.e621.net/data/preview/a.webp","sample_url":"https://static1.e621.net/data/sample/a.jpg","file_url":"https://static1.e621.net/data/a.jpg","uploader_id":515808,"uploader":"jonathanwolf","score":561,"fav_count":549,"is_favorited":false,"vote":0,"flags":"","pools":"","rating":"s","tags":"anthro wolf solo"}]""",
          ),
      )
      // 2. Live e621 v2 post detail response (root object with files/stats/tags array)
      server.enqueue(
        MockResponse()
          .setResponseCode(200)
          .setBody(
            """{"id":6920846,"created_at":"2026-12-11T03:23:34Z","files":{"meta":{"md5":"8fcaca","ext":"webm","size":9597079,"duration":17.4},"original":{"width":2560,"height":1920,"url":"https://static1.e621.net/data/v.webm"},"preview":{"jpg":"https://static1.e621.net/data/preview/v.jpg","webp":"https://static1.e621.net/data/preview/v.webp"},"sample":{"jpg":"https://static1.e621.net/data/sample/v.jpg"}},"uploader_name":"jonathanwolf","stats":{"score":{"total":561},"fav_count":549,"comment_count":9},"pools":[12],"sources":["https://example.invalid/src"],"tags":["anthro","wolf"]}""",
          ),
      )
      // 3. Legacy v1 wrapped {"posts": [...]} response remains supported
      server.enqueue(
        MockResponse()
          .setResponseCode(200)
          .setBody(
            """{"posts":[{"id":101,"rating":"s","score":{"total":42},"fav_count":10,"file":{"width":800,"height":600,"ext":"png","size":12345,"md5":"abc","url":"https://static1.e621.net/data/101.png"},"sample":{"url":"https://static1.e621.net/data/sample/101.jpg"},"preview":{"url":"https://static1.e621.net/data/preview/101.jpg"},"tags":{"general":["fox","solo"]},"pools":[55],"flags":{"pending":false},"uploader_id":9,"uploader_name":"tester"}]}""",
          ),
      )
      server.enqueue(MockResponse().setResponseCode(302).addHeader("Location", "/favorites.json"))

      val policy = NetworkPolicy(apiOriginOverride = server.url("/"))
      val client = E621Client(policy = policy, appVersion = "1.0.0", rateIntervalMs = 10L)

      val v2Posts = client.search("order:hot").getOrThrow()
      assertEquals(1, v2Posts.size)
      assertEquals(6920846L, v2Posts[0].id)
      assertEquals("jpg", v2Posts[0].fileExt)
      assertEquals("https://static1.e621.net/data/preview/a.webp", v2Posts[0].previewWebp)
      assertEquals("anthro wolf solo", v2Posts[0].tags)
      assertEquals("jonathanwolf", v2Posts[0].uploader)
      assertEquals(561, v2Posts[0].score)

      val v2Detail = client.postDetail(6920846L).getOrThrow()
      assertEquals("https://static1.e621.net/data/v.webm", v2Detail.fileUrl)
      assertEquals("webm", v2Detail.fileExt)
      assertEquals(561, v2Detail.score)
      assertEquals(549, v2Detail.favCount)
      assertEquals(9, v2Detail.commentCount)
      assertEquals(listOf("anthro", "wolf"), v2Detail.tagsByCategory["general"])
      assertEquals(listOf(12L), v2Detail.pools)

      val v1Posts = client.search("fox").getOrThrow()
      assertEquals(1, v1Posts.size)
      assertEquals(101L, v1Posts[0].id)
      assertEquals("fox solo", v1Posts[0].tags)

      val favRes = client.favoritePost(101L, true)
      assertTrue("POST mutation redirect must fail", favRes.isFailure)
    } finally {
      server.shutdown()
    }
  }

  @Test
  fun testUpdateSemverComparison() {
    assertTrue(UpdateChecker.isNewerSemver("1.1.0", "1.0.0"))
    assertTrue(UpdateChecker.isNewerSemver("2.0.0", "1.9.9"))
    assertTrue(UpdateChecker.isNewerSemver("1.0.1", "1.0.0"))
    assertFalse(UpdateChecker.isNewerSemver("1.0.0", "1.0.0"))
    assertFalse(UpdateChecker.isNewerSemver("0.9.9", "1.0.0"))
  }
}
