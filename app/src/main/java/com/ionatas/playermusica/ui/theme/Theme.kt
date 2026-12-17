package com.ionatas.playermusica.ui.theme

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp

// Paleta escura pensada para OLED: preto profundo, superfícies em camadas, violeta de destaque.
object Pm {
    val Bg = Color(0xFF0B0B10)
    val Surface = Color(0xFF14141B)
    val SurfaceHigh = Color(0xFF1D1D27)
    val SurfaceHighest = Color(0xFF272734)
    val Outline = Color(0xFF2E2E3C)
    val Text = Color(0xFFF2F2F7)
    val TextDim = Color(0xFFA0A0B2)
    val TextFaint = Color(0xFF6C6C7E)
    val Accent = Color(0xFF8B7CFF)
    val Accent2 = Color(0xFF5CE1E6)
    val Danger = Color(0xFFFF5C7A)
}

/** Cor de destaque atual (muda com a capa da música tocando). */
val LocalAccent = staticCompositionLocalOf { Pm.Accent }

private val scheme = darkColorScheme(
    primary = Pm.Accent,
    onPrimary = Color(0xFF14102E),
    secondary = Pm.Accent2,
    background = Pm.Bg,
    onBackground = Pm.Text,
    surface = Pm.Surface,
    onSurface = Pm.Text,
    surfaceVariant = Pm.SurfaceHigh,
    onSurfaceVariant = Pm.TextDim,
    surfaceContainer = Pm.Surface,
    surfaceContainerHigh = Pm.SurfaceHigh,
    surfaceContainerHighest = Pm.SurfaceHighest,
    surfaceContainerLow = Pm.Bg,
    outline = Pm.Outline,
    outlineVariant = Pm.Outline,
    error = Pm.Danger,
)

private val base = Typography()
private val typography = base.copy(
    headlineLarge = base.headlineLarge.copy(fontWeight = FontWeight.Bold, letterSpacing = (-0.5).sp),
    headlineMedium = base.headlineMedium.copy(fontWeight = FontWeight.Bold, letterSpacing = (-0.5).sp),
    titleLarge = base.titleLarge.copy(fontWeight = FontWeight.SemiBold),
    titleMedium = base.titleMedium.copy(fontWeight = FontWeight.SemiBold),
    labelSmall = TextStyle(fontSize = 11.sp, fontWeight = FontWeight.Medium, letterSpacing = 0.4.sp),
)

@Composable
fun PlayerMusicaTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = scheme, typography = typography, content = content)
}
