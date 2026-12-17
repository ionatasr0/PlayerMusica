package com.ionatas.playermusica

import android.app.Application
import com.ionatas.playermusica.data.ArtworkLoader
import com.ionatas.playermusica.data.LibraryRepository
import com.ionatas.playermusica.playback.PlayerController

class PlayerApp : Application() {
    lateinit var library: LibraryRepository
        private set
    lateinit var player: PlayerController
        private set
    lateinit var artwork: ArtworkLoader
        private set

    override fun onCreate() {
        super.onCreate()
        instance = this
        library = LibraryRepository(this)
        artwork = ArtworkLoader(this)
        player = PlayerController(this, library)
    }

    companion object {
        lateinit var instance: PlayerApp
            private set
    }
}
