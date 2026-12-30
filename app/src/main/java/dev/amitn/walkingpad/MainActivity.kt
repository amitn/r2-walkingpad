package dev.amitn.walkingpad

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.viewModels
import dev.amitn.walkingpad.ui.PadApp
import dev.amitn.walkingpad.ui.PadTheme

class MainActivity : ComponentActivity() {
    private val viewModel: PadViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            PadTheme {
                PadApp(viewModel.controller)
            }
        }
    }
}
