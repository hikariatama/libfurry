package so.avx.libfurry.ui

import android.graphics.BitmapShader
import android.graphics.Shader
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.remember
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.ShaderBrush
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.res.imageResource
import so.avx.libfurry.R
import so.avx.libfurry.core.ThemeMode

data class LibfurryPalette(
  val light: Boolean,
  val bg: Color,
  val text: Color,
  val muted: Color,
  val placeholder: Color,
  val glassFill: Color,
  val glassBorder: Color,
  val popoverFill: Color,
  val hoverFill: Color,
  val separator: Color,
  val accent: Color,
  val accentFill: Color,
  val accentBorder: Color,
  val tileBg: Color,
  val tileBorder: Color,
  val skeleton: Color,
  val viewerBackdrop: Color,
  val motionBadgeBg: Color,
  val motionBadgeFg: Color,
  val blacklistWarnRing: Color,
  val blacklistWarnTint: Color,
  val blacklistBadgeBg: Color,
  val blacklistBadgeFg: Color,
  val issueText: Color,
  val inputBg: Color,
)

private val DarkPalette = LibfurryPalette(
  light = false,
  bg = Color(0xFF202020),
  text = Color(0xFFF1EEEE),
  muted = Color(0xFF8D878B),
  placeholder = Color(0xFF817D80),
  glassFill = Color(0xE2202020),
  glassBorder = Color(0x26FFFFFF),
  popoverFill = Color(0xF61D1C1F),
  hoverFill = Color(0x1EFFFFFF),
  separator = Color(0x24FFFFFF),
  accent = Color(0xFF9B94ED),
  accentFill = Color(0x48928BF6),
  accentBorder = Color(0x7AA69DFF),
  tileBg = Color(0x6C202020),
  tileBorder = Color(0x1CFFFFFF),
  skeleton = Color(0xFF2B292C),
  viewerBackdrop = Color(0xFF0D0C0D),
  motionBadgeBg = Color(0xC81A1818),
  motionBadgeFg = Color(0xFFF1EEEE),
  blacklistWarnRing = Color(0xEBF59E0B),
  blacklistWarnTint = Color(0x1CF59E0B),
  blacklistBadgeBg = Color(0xDA221606),
  blacklistBadgeFg = Color(0xFFFBBF24),
  issueText = Color(0xFFE7B6B6),
  inputBg = Color(0xFF282628),
)

private val LightPalette = LibfurryPalette(
  light = true,
  bg = Color(0xFFEFEDF0),
  text = Color(0xFF28252A),
  muted = Color(0xFF6F6872),
  placeholder = Color(0xFF8E8990),
  glassFill = Color(0xECFAF8FB),
  glassBorder = Color(0x263F3041),
  popoverFill = Color(0xFAFAF8FB),
  hoverFill = Color(0x162A1E2C),
  separator = Color(0x24372C39),
  accent = Color(0xFF7668BF),
  accentFill = Color(0x2E7668BF),
  accentBorder = Color(0x697668BF),
  tileBg = Color(0x76FFFFFF),
  tileBorder = Color(0x22382B3A),
  skeleton = Color(0xFFD9D6DC),
  viewerBackdrop = Color(0xFFE9E6EB),
  motionBadgeBg = Color(0xCD1A181C),
  motionBadgeFg = Color(0xFFFFFFFF),
  blacklistWarnRing = Color(0xEBD97706),
  blacklistWarnTint = Color(0x18D97706),
  blacklistBadgeBg = Color(0xDA2B1A06),
  blacklistBadgeFg = Color(0xFFFBBF24),
  issueText = Color(0xFFA62B35),
  inputBg = Color(0xFFF8F6F9),
)

val LocalLibfurryPalette = staticCompositionLocalOf { DarkPalette }

@Composable
fun LibfurryTheme(
  mode: ThemeMode,
  content: @Composable () -> Unit,
) {
  val systemDark = isSystemInDarkTheme()
  val isLight = when (mode) {
    ThemeMode.LIGHT -> true
    ThemeMode.DARK -> false
    ThemeMode.SYSTEM -> !systemDark
  }
  val pal = if (isLight) LightPalette else DarkPalette
  val colorScheme = if (isLight) {
    lightColorScheme(
      primary = pal.accent,
      background = pal.bg,
      surface = pal.popoverFill,
      onBackground = pal.text,
      onSurface = pal.text,
    )
  } else {
    darkColorScheme(
      primary = pal.accent,
      background = pal.bg,
      surface = pal.popoverFill,
      onBackground = pal.text,
      onSurface = pal.text,
    )
  }
  CompositionLocalProvider(LocalLibfurryPalette provides pal) {
    MaterialTheme(colorScheme = colorScheme, content = content)
  }
}

@Composable
fun TiledBackground(modifier: Modifier = Modifier) {
  val pal = LocalLibfurryPalette.current
  val tileImg = ImageBitmap.imageResource(R.drawable.bg_tile)
  val shaderBrush = remember(tileImg) {
    val shader = BitmapShader(tileImg.asAndroidBitmap(), Shader.TileMode.REPEAT, Shader.TileMode.REPEAT)
    ShaderBrush(shader)
  }
  Canvas(modifier = modifier.fillMaxSize()) {
    drawRect(pal.bg)
    drawRect(brush = shaderBrush, alpha = if (pal.light) 0.05f else 0.14f)
  }
}
