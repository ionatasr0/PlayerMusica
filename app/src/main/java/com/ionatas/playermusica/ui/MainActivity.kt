package com.ionatas.playermusica.ui

import android.Manifest
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.material3.Surface
import androidx.compose.runtime.mutableStateOf
import androidx.core.content.ContextCompat
import androidx.lifecycle.lifecycleScope
import com.ionatas.playermusica.PlayerApp
import com.ionatas.playermusica.ui.theme.Pm
import com.ionatas.playermusica.ui.theme.PlayerMusicaTheme
import kotlinx.coroutines.launch

class MainActivity : ComponentActivity() {

    private val hasPermission = mutableStateOf(false)

    private val audioPermission =
        if (Build.VERSION.SDK_INT >= 33) Manifest.permission.READ_MEDIA_AUDIO else Manifest.permission.READ_EXTERNAL_STORAGE

    private val requestPerms = registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { res ->
        hasPermission.value = res[audioPermission] == true || granted()
        if (hasPermission.value) loadLibrary()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.dark(android.graphics.Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.dark(android.graphics.Color.TRANSPARENT),
        )
        super.onCreate(savedInstanceState)
        hasPermission.value = granted()
        setContent {
            PlayerMusicaTheme {
                // Surface define a cor de conteúdo padrão (texto/ícones claros sobre o fundo escuro)
                Surface(color = Pm.Bg, contentColor = Pm.Text) {
                    AppRoot(hasPermission = hasPermission.value, onRequestPermission = ::askPermissions)
                }
            }
        }
        if (hasPermission.value) loadLibrary() else askPermissions()
    }

    private fun granted() = ContextCompat.checkSelfPermission(this, audioPermission) == PackageManager.PERMISSION_GRANTED

    private fun askPermissions() {
        val perms = mutableListOf(audioPermission)
        if (Build.VERSION.SDK_INT >= 33) perms += Manifest.permission.POST_NOTIFICATIONS
        requestPerms.launch(perms.toTypedArray())
    }

    private fun loadLibrary() {
        val app = PlayerApp.instance
        lifecycleScope.launch {
            app.library.refresh()
            app.player.restore()
        }
    }
}
