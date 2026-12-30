package dev.amitn.walkingpad

import android.app.Application
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope

/** Keeps the connection alive across rotation; it ends when the activity is finished. */
class PadViewModel(app: Application) : AndroidViewModel(app) {
    val controller = PadController(app, viewModelScope)

    override fun onCleared() = controller.close()
}
