package com.rounit.raycast

import android.content.Context
import android.util.AttributeSet
import android.view.SurfaceView
import android.view.View.MeasureSpec

/** SurfaceView that keeps the stream's aspect ratio: largest fit inside the parent, no stretching. */
class AspectRatioSurfaceView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : SurfaceView(context, attrs) {

    // Must match the virtual monitor size (virtual-display.sh default 1600x1068).
    private val ratioW = 1600
    private val ratioH = 1068

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val maxW = MeasureSpec.getSize(widthMeasureSpec)
        val maxH = MeasureSpec.getSize(heightMeasureSpec)
        var w = maxW
        var h = maxW * ratioH / ratioW
        if (h > maxH) {
            h = maxH
            w = maxH * ratioW / ratioH
        }
        setMeasuredDimension(w, h)
    }
}
