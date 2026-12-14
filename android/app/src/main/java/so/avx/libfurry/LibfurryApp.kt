package so.avx.libfurry

import android.app.Application
import android.os.Build
import coil3.ImageLoader
import coil3.PlatformContext
import coil3.SingletonImageLoader
import coil3.disk.DiskCache
import coil3.gif.AnimatedImageDecoder
import coil3.gif.GifDecoder
import coil3.memory.MemoryCache
import coil3.network.okhttp.OkHttpNetworkFetcherFactory
import okhttp3.OkHttpClient
import okhttp3.Response
import okio.Path.Companion.toOkioPath
import so.avx.libfurry.core.NetworkPolicy
import java.io.File
import java.io.IOException
import java.util.concurrent.TimeUnit

class LibfurryApp : Application(), SingletonImageLoader.Factory {
  val networkPolicy: NetworkPolicy = NetworkPolicy()

  val mediaOkHttpClient: OkHttpClient by lazy {
    val ua = "libfurry/${BuildConfig.APP_VERSION} (Android; by hikariatama)"
    OkHttpClient.Builder()
      .followRedirects(false)
      .followSslRedirects(false)
      .connectTimeout(15, TimeUnit.SECONDS)
      .readTimeout(30, TimeUnit.SECONDS)
      .addInterceptor { chain ->
        var req = chain.request().newBuilder()
          .header("User-Agent", ua)
          .build()
        var hops = 0
        while (true) {
          if (!networkPolicy.isAllowedMediaUrl(req.url)) {
            throw IOException("Blocked disallowed media host: ${req.url.host}")
          }
          val resp: Response = chain.proceed(req)
          if (resp.code in setOf(301, 302, 303, 307, 308)) {
            val loc = resp.header("Location")
            resp.close()
            val nextUrl = networkPolicy.validateRedirect(
              fromUrl = req.url,
              locationHeader = loc,
              method = req.method,
              isMedia = true,
              hopCount = hops,
            ).getOrElse { throw IOException(it.message, it) }
            hops++
            req = req.newBuilder().url(nextUrl).build()
          } else {
            return@addInterceptor resp
          }
        }
        @Suppress("UNREACHABLE_CODE")
        throw IOException("Unreachable")
      }
      .build()
  }

  override fun newImageLoader(context: PlatformContext): ImageLoader {
    return ImageLoader.Builder(context)
      .components {
        add(OkHttpNetworkFetcherFactory(callFactory = { mediaOkHttpClient }))
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
          add(AnimatedImageDecoder.Factory())
        } else {
          add(GifDecoder.Factory())
        }
      }
      .memoryCache {
        MemoryCache.Builder()
          .maxSizePercent(context, 0.22)
          .build()
      }
      .diskCache {
        DiskCache.Builder()
          .directory(File(cacheDir, "image_cache").toOkioPath())
          .maxSizeBytes(64L * 1024L * 1024L)
          .build()
      }
      .build()
  }
}
