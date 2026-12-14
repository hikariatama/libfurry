package so.avx.libfurry

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.viewModels
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import so.avx.libfurry.ui.AppModalSheets
import so.avx.libfurry.ui.GalleryScreen
import so.avx.libfurry.ui.LibfurryTheme
import so.avx.libfurry.ui.LocalLibfurryPalette
import so.avx.libfurry.ui.ViewerScreen

class MainActivity : ComponentActivity() {
  private val viewModel: MainViewModel by viewModels()

  override fun onCreate(savedInstanceState: Bundle?) {
    super.onCreate(savedInstanceState)
    enableEdgeToEdge()
    setContent {
      val state by viewModel.state.collectAsState()
      LibfurryTheme(mode = state.settings.themeMode) {
        val pal = LocalLibfurryPalette.current

        BackHandler(enabled = state.openPostId != null || state.activeSheet != ActiveSheet.NONE) {
          when {
            state.activeSheet != ActiveSheet.NONE -> viewModel.closeSheet()
            state.openPostId != null -> viewModel.closeViewer()
          }
        }

        Box(modifier = Modifier.fillMaxSize()) {
          GalleryScreen(state = state, viewModel = viewModel)

          if (state.openPostId != null) {
            ViewerScreen(state = state, viewModel = viewModel)
          }

          AppModalSheets(state = state, viewModel = viewModel)

          AnimatedVisibility(
            visible = state.toastMessage != null,
            enter = fadeIn(),
            exit = fadeOut(),
            modifier = Modifier
              .align(Alignment.BottomCenter)
              .navigationBarsPadding()
              .padding(bottom = 74.dp, start = 20.dp, end = 20.dp),
          ) {
            Box(
              modifier = Modifier
                .clip(RoundedCornerShape(18.dp))
                .background(pal.popoverFill)
                .border(1.dp, pal.glassBorder, RoundedCornerShape(18.dp))
                .padding(horizontal = 16.dp, vertical = 10.dp),
            ) {
              Text(
                text = state.toastMessage.orEmpty(),
                color = pal.text,
                fontSize = 13.sp,
                fontWeight = FontWeight.Medium,
              )
            }
          }
        }
      }
    }
  }
}
