package io.github.pepe6500.optiremote

import android.graphics.Color
import android.view.View
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.enableEdgeToEdge
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat.Type
import androidx.core.view.updatePadding

/** 앱의 바탕이 늘 어두우므로 휴대폰이 밝은 모드여도 상태 줄의 글자는 밝게 둔다. */
fun ComponentActivity.drawBehindBars() =
    enableEdgeToEdge(SystemBarStyle.dark(Color.TRANSPARENT), SystemBarStyle.dark(Color.TRANSPARENT))

/** 상태 줄, 내비게이션 막대, 노치, 화상 키보드가 내용을 가리지 않게 가장자리를 비운다. */
fun View.keepClearOfBars(top: Boolean = true) {
    ViewCompat.setOnApplyWindowInsetsListener(this) { view, insets ->
        val bars = insets.getInsets(Type.systemBars() or Type.displayCutout() or Type.ime())
        view.updatePadding(bars.left, if (top) bars.top else 0, bars.right, bars.bottom)
        insets
    }
}
