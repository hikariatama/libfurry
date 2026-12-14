package so.avx.libfurry.core

import android.content.Context
import androidx.security.crypto.EncryptedSharedPreferences
import androidx.security.crypto.MasterKey
import kotlinx.serialization.encodeToString
import kotlinx.serialization.json.Json
import java.io.File

/**
 * Persists credentials in Android Keystore (EncryptedSharedPreferences)
 * and app settings in an atomic JSON file with corrupt-original preservation (.damaged-*).
 */
class AppStorage(private val context: Context) {
  private val json = Json {
    ignoreUnknownKeys = true
    prettyPrint = true
    encodeDefaults = true
  }

  private val settingsFile: File get() = File(context.filesDir, "settings.json")
  private var settingsWritable = true

  private val securePrefs by lazy {
    val masterKey = MasterKey.Builder(context)
      .setKeyScheme(MasterKey.KeyScheme.AES256_GCM)
      .build()
    EncryptedSharedPreferences.create(
      context,
      "libfurry_credentials",
      masterKey,
      EncryptedSharedPreferences.PrefKeyEncryptionScheme.AES256_SIV,
      EncryptedSharedPreferences.PrefValueEncryptionScheme.AES256_GCM,
    )
  }

  fun loadCredentials(): Credentials? = runCatching {
    val user = securePrefs.getString("username", "").orEmpty().trim()
    val key = securePrefs.getString("api_key", "").orEmpty().trim()
    Credentials(user, key).takeIf { it.isValid }
  }.getOrNull()

  fun saveCredentials(creds: Credentials): Result<Unit> = runCatching {
    check(creds.isValid) { "Invalid credentials" }
    securePrefs.edit()
      .putString("username", creds.username.trim())
      .putString("api_key", creds.apiKey.trim())
      .apply()
  }

  fun clearCredentials(): Result<Unit> = runCatching {
    securePrefs.edit().clear().apply()
  }

  fun loadSettings(): AppSettings {
    val f = settingsFile
    if (!f.exists()) return AppSettings()
    return try {
      json.decodeFromString<AppSettings>(f.readText())
    } catch (_: Exception) {
      val backup = File(f.parentFile, "${f.name}.damaged-${System.currentTimeMillis()}")
      val preserved = f.renameTo(backup)
      if (!preserved) {
        // Block future writes if preserving the corrupt original failed.
        settingsWritable = false
      }
      AppSettings()
    }
  }

  fun saveSettings(settings: AppSettings): Boolean {
    if (!settingsWritable) return false
    return runCatching {
      val tmp = File(settingsFile.parentFile, "${settingsFile.name}.tmp")
      tmp.writeText(json.encodeToString(settings))
      if (!tmp.renameTo(settingsFile)) {
        tmp.copyTo(settingsFile, overwrite = true)
        tmp.delete()
      }
      true
    }.getOrDefault(false)
  }
}
