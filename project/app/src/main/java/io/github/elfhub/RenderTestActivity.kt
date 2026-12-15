package io.github.elfhub

import android.app.ActivityManager
import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.opengl.GLES20
import android.opengl.GLSurfaceView
import android.opengl.Matrix
import android.os.Bundle
import android.os.SystemClock
import android.view.MenuItem
import android.view.MotionEvent
import android.view.View
import android.widget.TextView
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer
import java.util.Locale
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10
import kotlin.math.sin

/**
 * Pure geometry, stress-preset, and camera-math helpers for [RenderTestActivity].
 * Kept independent of Android EGL/GL state so unit tests can verify mesh topology,
 * outward winding, and projection bounds on the JVM.
 */
object RenderTestCube {
    /** Floats per vertex: position(3) + normal(3) + color(3) + uv(2). */
    const val FLOATS_PER_VERTEX = 11
    const val STRIDE_BYTES = FLOATS_PER_VERTEX * 4
    const val CUBE_VERTEX_COUNT = 36
    const val CUBE_TRIANGLE_COUNT = 12
    const val EDGE_VERTEX_COUNT = 24

    data class StressPreset(val gridSize: Int, val label: String) {
        val cubeCount: Int get() = gridSize * gridSize * gridSize
        val triangleCount: Int get() = cubeCount * CUBE_TRIANGLE_COUNT
    }

    @JvmField
    val STRESS_PRESETS: List<StressPreset> = listOf(
        StressPreset(1, "1×"),
        StressPreset(4, "64×"),
        StressPreset(8, "512×"),
        StressPreset(12, "1728×")
    )

    private fun buildCubeVertices(): FloatArray {
        val h = 0.5f
        val out = FloatArray(CUBE_VERTEX_COUNT * FLOATS_PER_VERTEX)
        var offset = 0

        fun emitVertex(
            x: Float, y: Float, z: Float,
            nx: Float, ny: Float, nz: Float,
            r: Float, g: Float, b: Float,
            u: Float, v: Float
        ) {
            out[offset++] = x
            out[offset++] = y
            out[offset++] = z
            out[offset++] = nx
            out[offset++] = ny
            out[offset++] = nz
            out[offset++] = r
            out[offset++] = g
            out[offset++] = b
            out[offset++] = u
            out[offset++] = v
        }

        // Emit a CCW quad as two triangles: (bl, br, tr) and (bl, tr, tl)
        fun emitFace(
            bl: FloatArray, br: FloatArray, tr: FloatArray, tl: FloatArray,
            nx: Float, ny: Float, nz: Float,
            r: Float, g: Float, b: Float
        ) {
            emitVertex(bl[0], bl[1], bl[2], nx, ny, nz, r, g, b, 0f, 0f)
            emitVertex(br[0], br[1], br[2], nx, ny, nz, r, g, b, 1f, 0f)
            emitVertex(tr[0], tr[1], tr[2], nx, ny, nz, r, g, b, 1f, 1f)

            emitVertex(bl[0], bl[1], bl[2], nx, ny, nz, r, g, b, 0f, 0f)
            emitVertex(tr[0], tr[1], tr[2], nx, ny, nz, r, g, b, 1f, 1f)
            emitVertex(tl[0], tl[1], tl[2], nx, ny, nz, r, g, b, 0f, 1f)
        }

        // +Z Front (Coral Red)
        emitFace(
            floatArrayOf(-h, -h, h), floatArrayOf(h, -h, h),
            floatArrayOf(h, h, h), floatArrayOf(-h, h, h),
            0f, 0f, 1f, 0.96f, 0.36f, 0.42f
        )
        // -Z Back (Cyan)
        emitFace(
            floatArrayOf(h, -h, -h), floatArrayOf(-h, -h, -h),
            floatArrayOf(-h, h, -h), floatArrayOf(h, h, -h),
            0f, 0f, -1f, 0.16f, 0.80f, 0.88f
        )
        // +X Right (Emerald Green)
        emitFace(
            floatArrayOf(h, -h, h), floatArrayOf(h, -h, -h),
            floatArrayOf(h, h, -h), floatArrayOf(h, h, h),
            1f, 0f, 0f, 0.22f, 0.84f, 0.56f
        )
        // -X Left (Warm Amber)
        emitFace(
            floatArrayOf(-h, -h, -h), floatArrayOf(-h, -h, h),
            floatArrayOf(-h, h, h), floatArrayOf(-h, h, -h),
            -1f, 0f, 0f, 0.98f, 0.72f, 0.22f
        )
        // +Y Top (Royal Blue)
        emitFace(
            floatArrayOf(-h, h, h), floatArrayOf(h, h, h),
            floatArrayOf(h, h, -h), floatArrayOf(-h, h, -h),
            0f, 1f, 0f, 0.32f, 0.56f, 0.98f
        )
        // -Y Bottom (Violet)
        emitFace(
            floatArrayOf(-h, -h, -h), floatArrayOf(h, -h, -h),
            floatArrayOf(h, -h, h), floatArrayOf(-h, -h, h),
            0f, -1f, 0f, 0.68f, 0.44f, 0.98f
        )

        return out
    }

    private fun buildEdgeVertices(): FloatArray {
        val h = 0.502f
        val corners = arrayOf(
            floatArrayOf(-h, -h, h),  // 0: FBL
            floatArrayOf(h, -h, h),   // 1: FBR
            floatArrayOf(h, h, h),    // 2: FTR
            floatArrayOf(-h, h, h),   // 3: FTL
            floatArrayOf(-h, -h, -h), // 4: BBL
            floatArrayOf(h, -h, -h),  // 5: BBR
            floatArrayOf(h, h, -h),   // 6: BTR
            floatArrayOf(-h, h, -h)   // 7: BTL
        )
        val edges = intArrayOf(
            0, 1, 1, 2, 2, 3, 3, 0, // front loop
            4, 5, 5, 6, 6, 7, 7, 4, // back loop
            0, 4, 1, 5, 2, 6, 3, 7  // side pillars
        )
        val out = FloatArray(EDGE_VERTEX_COUNT * FLOATS_PER_VERTEX)
        var offset = 0
        for (idx in edges) {
            val c = corners[idx]
            out[offset++] = c[0]
            out[offset++] = c[1]
            out[offset++] = c[2]
            out[offset++] = 0f
            out[offset++] = 0f
            out[offset++] = 1f
            out[offset++] = 0.45f
            out[offset++] = 0.88f
            out[offset++] = 1.00f
            out[offset++] = 0.5f
            out[offset++] = 0.5f
        }
        return out
    }

    @JvmField
    val CUBE_VERTICES: FloatArray = buildCubeVertices()

    @JvmField
    val EDGE_VERTICES: FloatArray = buildEdgeVertices()

    /**
     * Computes camera Z distance so the cube/lattice stays comfortably framed
     * in both tall portrait and wide landscape viewports.
     */
    @JvmStatic
    fun computeCameraDistance(width: Int, height: Int): Float {
        val safeW = width.coerceAtLeast(1)
        val safeH = height.coerceAtLeast(1)
        val aspect = safeW.toFloat() / safeH.toFloat()
        val effectiveAspect = aspect.coerceIn(0.35f, 1.0f)
        // tan(45° / 2) = 0.41421356
        return 1.48f / (0.41421356f * effectiveAspect)
    }

    @JvmStatic
    fun buildFloatBuffer(data: FloatArray): FloatBuffer =
        ByteBuffer.allocateDirect(data.size * 4)
            .order(ByteOrder.nativeOrder())
            .asFloatBuffer()
            .apply {
                put(data)
                position(0)
            }
}

/**
 * Interactive OpenGL ES 3.0 (with 2.0 fallback) 3D rotating cube render test
 * launched from [DeveloperSettingsActivity].
 *
 * Displays live FPS / frame time, GPU driver metadata, and an offscreen
 * `GL_RGB` vs `GL_RGBA` FBO compatibility probe (directly diagnosing the
 * driver FBO compatibility), plus 1×–1728× cube stress presets,
 * solid/wireframe mode, and touch-drag rotation.
 */
class RenderTestActivity : ThemedActivity() {

    private lateinit var glSurfaceView: GLSurfaceView
    private lateinit var hudCard: View
    private lateinit var hudFpsView: TextView
    private lateinit var hudInfoView: TextView
    private lateinit var controlsCard: View
    private lateinit var hintView: TextView

    private lateinit var presetButtons: List<TextView>
    private lateinit var btnPause: TextView
    private lateinit var btnWireframe: TextView
    private lateinit var btnReset: TextView

    private lateinit var renderer: CubeRenderer

    private var activePresetIndex = 0
    private var paused = false
    private var wireframe = false
    private var lastTouchX = 0f
    private var lastTouchY = 0f
    private var hasDragged = false
    private var accentColor = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_render_test)
        actionBar?.setDisplayHomeAsUpEnabled(true)

        accentColor = UiKit.primaryColor(this)

        glSurfaceView = findViewById(R.id.render_test_surface)
        hudCard = findViewById(R.id.render_test_hud_card)
        hudFpsView = findViewById(R.id.render_test_hud_fps)
        hudInfoView = findViewById(R.id.render_test_hud_info)
        controlsCard = findViewById(R.id.render_test_controls)
        hintView = findViewById(R.id.render_test_hint)

        presetButtons = listOf(
            findViewById(R.id.btn_render_preset_1),
            findViewById(R.id.btn_render_preset_64),
            findViewById(R.id.btn_render_preset_512),
            findViewById(R.id.btn_render_preset_1728)
        )
        btnPause = findViewById(R.id.btn_render_pause)
        btnWireframe = findViewById(R.id.btn_render_wireframe)
        btnReset = findViewById(R.id.btn_render_reset)

        styleOverlayPanels()

        val useGles3 = supportsGles3()
        glSurfaceView.setEGLContextClientVersion(if (useGles3) 3 else 2)
        // Explicitly request a 16-bit depth buffer; some Android drivers default to 0-bit depth.
        glSurfaceView.setEGLConfigChooser(8, 8, 8, 8, 16, 0)
        glSurfaceView.preserveEGLContextOnPause = true

        renderer = CubeRenderer(
            useGles3 = useGles3,
            onMetricsUpdate = { snapshot ->
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        renderHudSnapshot(snapshot)
                    }
                }
            }
        )
        glSurfaceView.setRenderer(renderer)
        glSurfaceView.renderMode = GLSurfaceView.RENDERMODE_CONTINUOUSLY

        wireTouchAndButtons()
        updateControlVisuals()

        hudFpsView.text = getString(R.string.dev_render_test_initializing)
        hudInfoView.text = ""
    }

    override fun onResume() {
        super.onResume()
        glSurfaceView.onResume()
    }

    override fun onPause() {
        glSurfaceView.onPause()
        super.onPause()
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        if (item.itemId == android.R.id.home) {
            finish()
            return true
        }
        return super.onOptionsItemSelected(item)
    }

    private fun supportsGles3(): Boolean {
        return try {
            val am = getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager
            (am?.deviceConfigurationInfo?.reqGlEsVersion ?: 0) >= 0x30000
        } catch (_: Throwable) {
            false
        }
    }

    private fun makeGlassBg(radiusDp: Int, fillColor: Int, strokeColor: Int): GradientDrawable =
        GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = UiKit.dp(this@RenderTestActivity, radiusDp.toFloat())
            setColor(fillColor)
            setStroke(UiKit.dpInt(this@RenderTestActivity, 1), strokeColor)
        }

    private fun styleOverlayPanels() {
        hudCard.background = makeGlassBg(
            radiusDp = 12,
            fillColor = Color.argb(196, 13, 17, 23),
            strokeColor = Color.argb(56, 255, 255, 255)
        )
        controlsCard.background = makeGlassBg(
            radiusDp = 16,
            fillColor = Color.argb(208, 15, 20, 28),
            strokeColor = Color.argb(48, 255, 255, 255)
        )
    }

    private fun updateControlVisuals() {
        val inactiveBg = Color.argb(38, 255, 255, 255)
        val inactiveStroke = Color.argb(36, 255, 255, 255)
        val activeStroke = Color.argb(140, 255, 255, 255)

        presetButtons.forEachIndexed { idx, tv ->
            val selected = idx == activePresetIndex
            tv.background = makeGlassBg(
                radiusDp = 10,
                fillColor = if (selected) accentColor else inactiveBg,
                strokeColor = if (selected) activeStroke else inactiveStroke
            )
            tv.setTextColor(if (selected) Color.WHITE else Color.argb(220, 229, 231, 235))
        }

        btnPause.text = getString(
            if (paused) R.string.dev_render_test_resume else R.string.dev_render_test_pause
        )
        btnPause.background = makeGlassBg(
            radiusDp = 10,
            fillColor = if (paused) accentColor else inactiveBg,
            strokeColor = if (paused) activeStroke else inactiveStroke
        )

        btnWireframe.text = getString(
            if (wireframe) R.string.dev_render_test_solid else R.string.dev_render_test_wireframe
        )
        btnWireframe.background = makeGlassBg(
            radiusDp = 10,
            fillColor = if (wireframe) accentColor else inactiveBg,
            strokeColor = if (wireframe) activeStroke else inactiveStroke
        )

        btnReset.background = makeGlassBg(
            radiusDp = 10,
            fillColor = inactiveBg,
            strokeColor = inactiveStroke
        )
    }

    @android.annotation.SuppressLint("ClickableViewAccessibility")
    private fun wireTouchAndButtons() {
        val density = resources.displayMetrics.density.coerceAtLeast(1f)
        glSurfaceView.setOnTouchListener { _, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    lastTouchX = event.x
                    lastTouchY = event.y
                    glSurfaceView.queueEvent { renderer.setDragging(true) }
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = (event.x - lastTouchX) / density
                    val dy = (event.y - lastTouchY) / density
                    lastTouchX = event.x
                    lastTouchY = event.y
                    if (!hasDragged && (kotlin.math.abs(dx) > 1.5f || kotlin.math.abs(dy) > 1.5f)) {
                        hasDragged = true
                        hintView.visibility = View.GONE
                    }
                    glSurfaceView.queueEvent { renderer.applyDragDelta(dx * 0.48f, dy * 0.48f) }
                    true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    glSurfaceView.queueEvent { renderer.setDragging(false) }
                    true
                }
                else -> false
            }
        }

        presetButtons.forEachIndexed { idx, tv ->
            val preset = RenderTestCube.STRESS_PRESETS[idx]
            tv.text = preset.label
            tv.setOnClickListener {
                activePresetIndex = idx
                updateControlVisuals()
                glSurfaceView.queueEvent { renderer.setPreset(preset) }
            }
        }

        btnPause.setOnClickListener {
            paused = !paused
            updateControlVisuals()
            val targetPaused = paused
            glSurfaceView.queueEvent { renderer.setPaused(targetPaused) }
        }

        btnWireframe.setOnClickListener {
            wireframe = !wireframe
            updateControlVisuals()
            val targetWire = wireframe
            glSurfaceView.queueEvent { renderer.setWireframe(targetWire) }
        }

        btnReset.setOnClickListener {
            paused = false
            wireframe = false
            activePresetIndex = 0
            updateControlVisuals()
            val firstPreset = RenderTestCube.STRESS_PRESETS[0]
            glSurfaceView.queueEvent {
                renderer.resetView(firstPreset)
            }
        }
    }

    private fun renderHudSnapshot(s: HudSnapshot) {
        val fpsColor = when {
            s.initError != null -> Color.parseColor("#FFF87171")
            s.fps <= 0f -> Color.parseColor("#FF93C5FD")
            s.fps >= 50f -> Color.parseColor("#FF6EE7B7")
            s.fps >= 25f -> Color.parseColor("#FFFBBF24")
            else -> Color.parseColor("#FFF87171")
        }
        hudFpsView.setTextColor(fpsColor)

        if (s.initError != null) {
            hudFpsView.text = getString(R.string.dev_render_test_error_title)
            hudInfoView.text = s.initError
            return
        }

        val fpsLine = if (s.fps <= 0f) {
            String.format(
                Locale.US,
                "--.- FPS · %d× (%d tris)",
                s.preset.cubeCount,
                s.preset.triangleCount
            )
        } else {
            String.format(
                Locale.US,
                "%.1f FPS · %.1f ms · %d× (%d tris)",
                s.fps,
                s.frameTimeMs,
                s.preset.cubeCount,
                s.preset.triangleCount
            )
        }
        hudFpsView.text = fpsLine

        val rgbStatus = if (s.fboRgbOk) "OK" else "FAIL"
        val rgbaStatus = if (s.fboRgbaOk) "OK" else "FAIL"
        val sb = StringBuilder(220)
        sb.append("GPU: ").append(s.glRenderer)
        if (s.glVendor.isNotEmpty()) {
            sb.append(" (").append(s.glVendor).append(')')
        }
        sb.append('\n')
        sb.append("API: ").append(s.glVersion)
        sb.append('\n')
        sb.append("RES: ").append(s.surfaceWidth).append('×').append(s.surfaceHeight)
        sb.append(" · MaxTex ").append(s.maxTextureSize)
        sb.append('\n')
        sb.append("FBO: RGB ").append(rgbStatus).append(" · RGBA ").append(rgbaStatus)
        if (s.glErrorCode != GLES20.GL_NO_ERROR) {
            sb.append(String.format(Locale.US, " · GL_ERR 0x%X", s.glErrorCode))
        }
        hudInfoView.text = sb.toString()
    }

    private data class HudSnapshot(
        val fps: Float,
        val frameTimeMs: Float,
        val preset: RenderTestCube.StressPreset,
        val glRenderer: String,
        val glVendor: String,
        val glVersion: String,
        val surfaceWidth: Int,
        val surfaceHeight: Int,
        val maxTextureSize: Int,
        val fboRgbOk: Boolean,
        val fboRgbaOk: Boolean,
        val glErrorCode: Int,
        val initError: String?
    )

    private class CubeRenderer(
        private val useGles3: Boolean,
        private val onMetricsUpdate: (HudSnapshot) -> Unit
    ) : GLSurfaceView.Renderer {

        private var programId = 0
        private var cubeVboId = 0
        private var edgeVboId = 0

        private var aPosLoc = -1
        private var aNormalLoc = -1
        private var aColorLoc = -1
        private var aUvLoc = -1
        private var uMvpLoc = -1
        private var uModelLoc = -1
        private var uWireframeLoc = -1

        private var initError: String? = null
        private var glRendererName = ""
        private var glVendorName = ""
        private var glVersionName = ""
        private var maxTextureSize = 0
        private var fboRgbOk = false
        private var fboRgbaOk = false
        private var lastGlError = GLES20.GL_NO_ERROR

        private var surfaceWidth = 1
        private var surfaceHeight = 1

        private var activePreset = RenderTestCube.STRESS_PRESETS[0]
        private var paused = false
        private var wireframe = false
        private var dragging = false

        private var rotX = 24f
        private var rotY = -34f
        private var spinPhase = 0f

        private var lastFrameNs = 0L
        private var fpsWindowStartNs = 0L
        private var fpsWindowFrames = 0

        // Pre-allocated scratch matrices (zero per-frame allocations)
        private val projMatrix = FloatArray(16)
        private val viewMatrix = FloatArray(16)
        private val viewProjMatrix = FloatArray(16)
        private val clusterMatrix = FloatArray(16)
        private val localMatrix = FloatArray(16)
        private val modelMatrix = FloatArray(16)
        private val mvpMatrix = FloatArray(16)

        private var lastMeasuredFps = 0f
        private var lastMeasuredFrameMs = 0f

        fun setPreset(preset: RenderTestCube.StressPreset) {
            activePreset = preset
            fpsWindowStartNs = SystemClock.elapsedRealtimeNanos()
            fpsWindowFrames = 0
            emitHud(lastMeasuredFps, lastMeasuredFrameMs)
        }

        fun setPaused(value: Boolean) {
            paused = value
        }

        fun setWireframe(value: Boolean) {
            wireframe = value
        }

        fun setDragging(value: Boolean) {
            dragging = value
        }

        fun applyDragDelta(deltaYawDeg: Float, deltaPitchDeg: Float) {
            rotY = (rotY + deltaYawDeg) % 360f
            rotX = (rotX + deltaPitchDeg).coerceIn(-89f, 89f)
        }

        fun resetView(preset: RenderTestCube.StressPreset) {
            activePreset = preset
            paused = false
            wireframe = false
            rotX = 24f
            rotY = -34f
            spinPhase = 0f
            fpsWindowStartNs = SystemClock.elapsedRealtimeNanos()
            fpsWindowFrames = 0
            emitHud(lastMeasuredFps, lastMeasuredFrameMs)
        }

        override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
            initError = null
            lastGlError = GLES20.GL_NO_ERROR
            programId = 0
            cubeVboId = 0
            edgeVboId = 0

            glRendererName = GLES20.glGetString(GLES20.GL_RENDERER)?.trim().orEmpty()
            glVendorName = GLES20.glGetString(GLES20.GL_VENDOR)?.trim().orEmpty()
            glVersionName = GLES20.glGetString(GLES20.GL_VERSION)?.trim().orEmpty()

            val texSizeBuf = IntArray(1)
            GLES20.glGetIntegerv(GLES20.GL_MAX_TEXTURE_SIZE, texSizeBuf, 0)
            maxTextureSize = texSizeBuf[0]

            fboRgbOk = probeOffscreenFbo(GLES20.GL_RGB)
            fboRgbaOk = probeOffscreenFbo(GLES20.GL_RGBA)

            GLES20.glClearColor(0.051f, 0.067f, 0.090f, 1.0f)
            GLES20.glEnable(GLES20.GL_DEPTH_TEST)
            GLES20.glDepthFunc(GLES20.GL_LEQUAL)
            GLES20.glEnable(GLES20.GL_CULL_FACE)
            GLES20.glCullFace(GLES20.GL_BACK)
            GLES20.glFrontFace(GLES20.GL_CCW)

            val vertSrc = if (useGles3) VERTEX_SHADER_ES3 else VERTEX_SHADER_ES2
            val fragSrc = if (useGles3) FRAGMENT_SHADER_ES3 else FRAGMENT_SHADER_ES2
            val prog = buildProgram(vertSrc, fragSrc)
            if (prog == 0) {
                emitHud(0f, 0f)
                return
            }
            programId = prog

            aPosLoc = GLES20.glGetAttribLocation(programId, "aPos")
            aNormalLoc = GLES20.glGetAttribLocation(programId, "aNormal")
            aColorLoc = GLES20.glGetAttribLocation(programId, "aColor")
            aUvLoc = GLES20.glGetAttribLocation(programId, "aUv")
            uMvpLoc = GLES20.glGetUniformLocation(programId, "uMvp")
            uModelLoc = GLES20.glGetUniformLocation(programId, "uModel")
            uWireframeLoc = GLES20.glGetUniformLocation(programId, "uWireframe")

            val buffers = IntArray(2)
            GLES20.glGenBuffers(2, buffers, 0)
            cubeVboId = buffers[0]
            edgeVboId = buffers[1]

            val cubeBuf = RenderTestCube.buildFloatBuffer(RenderTestCube.CUBE_VERTICES)
            GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, cubeVboId)
            GLES20.glBufferData(
                GLES20.GL_ARRAY_BUFFER,
                RenderTestCube.CUBE_VERTICES.size * 4,
                cubeBuf,
                GLES20.GL_STATIC_DRAW
            )

            val edgeBuf = RenderTestCube.buildFloatBuffer(RenderTestCube.EDGE_VERTICES)
            GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, edgeVboId)
            GLES20.glBufferData(
                GLES20.GL_ARRAY_BUFFER,
                RenderTestCube.EDGE_VERTICES.size * 4,
                edgeBuf,
                GLES20.GL_STATIC_DRAW
            )
            GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, 0)

            lastGlError = GLES20.glGetError()
            lastFrameNs = SystemClock.elapsedRealtimeNanos()
            fpsWindowStartNs = lastFrameNs
            fpsWindowFrames = 0
            emitHud(0f, 0f)
        }

        override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) {
            surfaceWidth = width.coerceAtLeast(1)
            surfaceHeight = height.coerceAtLeast(1)
            GLES20.glViewport(0, 0, surfaceWidth, surfaceHeight)

            val aspect = surfaceWidth.toFloat() / surfaceHeight.toFloat()
            val cameraZ = RenderTestCube.computeCameraDistance(surfaceWidth, surfaceHeight)
            Matrix.perspectiveM(projMatrix, 0, 45f, aspect, 0.1f, 60f)
            Matrix.setLookAtM(
                viewMatrix, 0,
                0f, 0f, cameraZ,
                0f, 0f, 0f,
                0f, 1f, 0f
            )
            Matrix.multiplyMM(viewProjMatrix, 0, projMatrix, 0, viewMatrix, 0)
            emitHud(lastMeasuredFps, lastMeasuredFrameMs)
        }

        override fun onDrawFrame(gl: GL10?) {
            val nowNs = SystemClock.elapsedRealtimeNanos()
            val dtSec = if (lastFrameNs == 0L) {
                0.016f
            } else {
                ((nowNs - lastFrameNs) / 1_000_000_000.0).toFloat().coerceIn(0f, 0.1f)
            }
            lastFrameNs = nowNs

            if (!paused && !dragging) {
                rotY = (rotY + dtSec * 38f) % 360f
                rotX = (rotX + sin((spinPhase * 0.7f).toDouble()).toFloat() * dtSec * 12f)
                    .coerceIn(-75f, 75f)
                spinPhase += dtSec
            }

            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT or GLES20.GL_DEPTH_BUFFER_BIT)
            if (programId == 0) return

            GLES20.glUseProgram(programId)

            val drawWire = wireframe
            val vbo = if (drawWire) edgeVboId else cubeVboId
            val primMode = if (drawWire) GLES20.GL_LINES else GLES20.GL_TRIANGLES
            val vertCount = if (drawWire) {
                RenderTestCube.EDGE_VERTEX_COUNT
            } else {
                RenderTestCube.CUBE_VERTEX_COUNT
            }

            if (drawWire) {
                GLES20.glDisable(GLES20.GL_CULL_FACE)
                GLES20.glLineWidth(2.0f)
            } else {
                GLES20.glEnable(GLES20.GL_CULL_FACE)
            }

            GLES20.glUniform1f(uWireframeLoc, if (drawWire) 1f else 0f)
            bindVertexBuffer(vbo)

            Matrix.setIdentityM(clusterMatrix, 0)
            Matrix.rotateM(clusterMatrix, 0, rotX, 1f, 0f, 0f)
            Matrix.rotateM(clusterMatrix, 0, rotY, 0f, 1f, 0f)

            val n = activePreset.gridSize
            if (n == 1) {
                Matrix.setIdentityM(localMatrix, 0)
                Matrix.scaleM(localMatrix, 0, 1.15f, 1.15f, 1.15f)
                Matrix.multiplyMM(modelMatrix, 0, clusterMatrix, 0, localMatrix, 0)
                Matrix.multiplyMM(mvpMatrix, 0, viewProjMatrix, 0, modelMatrix, 0)
                GLES20.glUniformMatrix4fv(uModelLoc, 1, false, modelMatrix, 0)
                GLES20.glUniformMatrix4fv(uMvpLoc, 1, false, mvpMatrix, 0)
                GLES20.glDrawArrays(primMode, 0, vertCount)
            } else {
                val totalSpan = 1.70f
                val step = totalSpan / n.toFloat()
                val halfSpan = (n - 1) * 0.5f * step
                val cubeScale = step * 0.62f
                val baseSpin = spinPhase * 55f

                for (ix in 0 until n) {
                    val tx = ix * step - halfSpan
                    for (iy in 0 until n) {
                        val ty = iy * step - halfSpan
                        for (iz in 0 until n) {
                            val tz = iz * step - halfSpan
                            val localAngle = baseSpin + (ix * 17 + iy * 29 + iz * 43).toFloat()

                            Matrix.setIdentityM(localMatrix, 0)
                            Matrix.translateM(localMatrix, 0, tx, ty, tz)
                            Matrix.rotateM(localMatrix, 0, localAngle, 0.45f, 1.0f, 0.25f)
                            Matrix.scaleM(localMatrix, 0, cubeScale, cubeScale, cubeScale)

                            Matrix.multiplyMM(modelMatrix, 0, clusterMatrix, 0, localMatrix, 0)
                            Matrix.multiplyMM(mvpMatrix, 0, viewProjMatrix, 0, modelMatrix, 0)

                            GLES20.glUniformMatrix4fv(uModelLoc, 1, false, modelMatrix, 0)
                            GLES20.glUniformMatrix4fv(uMvpLoc, 1, false, mvpMatrix, 0)
                            GLES20.glDrawArrays(primMode, 0, vertCount)
                        }
                    }
                }
            }

            unbindVertexBuffer()

            fpsWindowFrames++
            val windowNs = nowNs - fpsWindowStartNs
            if (windowNs >= 400_000_000L) {
                val fps = (fpsWindowFrames.toDouble() * 1_000_000_000.0 / windowNs.toDouble()).toFloat()
                val frameMs = (windowNs.toDouble() / (fpsWindowFrames.toDouble() * 1_000_000.0)).toFloat()
                val err = GLES20.glGetError()
                if (err != GLES20.GL_NO_ERROR) {
                    lastGlError = err
                }
                lastMeasuredFps = fps
                lastMeasuredFrameMs = frameMs
                fpsWindowStartNs = nowNs
                fpsWindowFrames = 0
                emitHud(fps, frameMs)
            }
        }

        private fun bindVertexBuffer(vboId: Int) {
            val stride = RenderTestCube.STRIDE_BYTES
            GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, vboId)
            if (aPosLoc >= 0) {
                GLES20.glEnableVertexAttribArray(aPosLoc)
                GLES20.glVertexAttribPointer(aPosLoc, 3, GLES20.GL_FLOAT, false, stride, 0)
            }
            if (aNormalLoc >= 0) {
                GLES20.glEnableVertexAttribArray(aNormalLoc)
                GLES20.glVertexAttribPointer(aNormalLoc, 3, GLES20.GL_FLOAT, false, stride, 12)
            }
            if (aColorLoc >= 0) {
                GLES20.glEnableVertexAttribArray(aColorLoc)
                GLES20.glVertexAttribPointer(aColorLoc, 3, GLES20.GL_FLOAT, false, stride, 24)
            }
            if (aUvLoc >= 0) {
                GLES20.glEnableVertexAttribArray(aUvLoc)
                GLES20.glVertexAttribPointer(aUvLoc, 2, GLES20.GL_FLOAT, false, stride, 36)
            }
        }

        private fun unbindVertexBuffer() {
            if (aPosLoc >= 0) GLES20.glDisableVertexAttribArray(aPosLoc)
            if (aNormalLoc >= 0) GLES20.glDisableVertexAttribArray(aNormalLoc)
            if (aColorLoc >= 0) GLES20.glDisableVertexAttribArray(aColorLoc)
            if (aUvLoc >= 0) GLES20.glDisableVertexAttribArray(aUvLoc)
            GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, 0)
        }

        private fun probeOffscreenFbo(format: Int): Boolean {
            val tex = IntArray(1)
            val fbo = IntArray(1)
            GLES20.glGenTextures(1, tex, 0)
            GLES20.glGenFramebuffers(1, fbo, 0)
            return try {
                GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, tex[0])
                GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_NEAREST)
                GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_NEAREST)
                GLES20.glTexImage2D(
                    GLES20.GL_TEXTURE_2D, 0, format, 64, 64, 0,
                    format, GLES20.GL_UNSIGNED_BYTE, null
                )
                GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, fbo[0])
                GLES20.glFramebufferTexture2D(
                    GLES20.GL_FRAMEBUFFER,
                    GLES20.GL_COLOR_ATTACHMENT0,
                    GLES20.GL_TEXTURE_2D,
                    tex[0],
                    0
                )
                val status = GLES20.glCheckFramebufferStatus(GLES20.GL_FRAMEBUFFER)
                status == GLES20.GL_FRAMEBUFFER_COMPLETE
            } catch (_: Throwable) {
                false
            } finally {
                GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, 0)
                GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, 0)
                GLES20.glDeleteFramebuffers(1, fbo, 0)
                GLES20.glDeleteTextures(1, tex, 0)
                // Clear any expected GL error from unsupported RGB FBO drivers
                while (GLES20.glGetError() != GLES20.GL_NO_ERROR) {
                    // drain
                }
            }
        }

        private fun compileShader(type: Int, src: String): Int {
            val shader = GLES20.glCreateShader(type)
            if (shader == 0) {
                initError = "glCreateShader($type) returned 0"
                return 0
            }
            GLES20.glShaderSource(shader, src)
            GLES20.glCompileShader(shader)
            val status = IntArray(1)
            GLES20.glGetShaderiv(shader, GLES20.GL_COMPILE_STATUS, status, 0)
            if (status[0] == 0) {
                val log = GLES20.glGetShaderInfoLog(shader).orEmpty().trim()
                GLES20.glDeleteShader(shader)
                initError = "Shader compile failed:\n$log"
                return 0
            }
            return shader
        }

        private fun buildProgram(vertSrc: String, fragSrc: String): Int {
            val vs = compileShader(GLES20.GL_VERTEX_SHADER, vertSrc)
            if (vs == 0) return 0
            val fs = compileShader(GLES20.GL_FRAGMENT_SHADER, fragSrc)
            if (fs == 0) {
                GLES20.glDeleteShader(vs)
                return 0
            }
            val prog = GLES20.glCreateProgram()
            if (prog == 0) {
                GLES20.glDeleteShader(vs)
                GLES20.glDeleteShader(fs)
                initError = "glCreateProgram() returned 0"
                return 0
            }
            GLES20.glAttachShader(prog, vs)
            GLES20.glAttachShader(prog, fs)
            GLES20.glLinkProgram(prog)
            val linkStatus = IntArray(1)
            GLES20.glGetProgramiv(prog, GLES20.GL_LINK_STATUS, linkStatus, 0)
            GLES20.glDeleteShader(vs)
            GLES20.glDeleteShader(fs)
            if (linkStatus[0] == 0) {
                val log = GLES20.glGetProgramInfoLog(prog).orEmpty().trim()
                GLES20.glDeleteProgram(prog)
                initError = "Program link failed:\n$log"
                return 0
            }
            return prog
        }

        private fun emitHud(fps: Float, frameMs: Float) {
            onMetricsUpdate(
                HudSnapshot(
                    fps = fps,
                    frameTimeMs = frameMs,
                    preset = activePreset,
                    glRenderer = glRendererName.ifEmpty { "Unknown" },
                    glVendor = glVendorName,
                    glVersion = glVersionName.ifEmpty { if (useGles3) "OpenGL ES 3.0" else "OpenGL ES 2.0" },
                    surfaceWidth = surfaceWidth,
                    surfaceHeight = surfaceHeight,
                    maxTextureSize = maxTextureSize,
                    fboRgbOk = fboRgbOk,
                    fboRgbaOk = fboRgbaOk,
                    glErrorCode = lastGlError,
                    initError = initError
                )
            )
        }

        companion object {
            private const val VERTEX_SHADER_ES3 = """#version 300 es
precision highp float;
in vec3 aPos;
in vec3 aNormal;
in vec3 aColor;
in vec2 aUv;

uniform mat4 uMvp;
uniform mat4 uModel;

out vec3 vNormal;
out vec3 vColor;
out vec2 vUv;

void main() {
    gl_Position = uMvp * vec4(aPos, 1.0);
    vNormal = mat3(uModel) * aNormal;
    vColor = aColor;
    vUv = aUv;
}
"""

            private const val FRAGMENT_SHADER_ES3 = """#version 300 es
precision mediump float;
in vec3 vNormal;
in vec3 vColor;
in vec2 vUv;

uniform float uWireframe;
out vec4 fragColor;

void main() {
    if (uWireframe > 0.5) {
        fragColor = vec4(vColor, 1.0);
        return;
    }
    vec3 n = normalize(vNormal);
    vec3 lightDir = normalize(vec3(0.55, 0.78, 0.90));
    vec3 viewDir = vec3(0.0, 0.0, 1.0);
    vec3 halfVec = normalize(lightDir + viewDir);

    float diff = max(dot(n, lightDir), 0.0);
    float backFill = max(dot(n, normalize(vec3(-0.6, -0.4, 0.35))), 0.0) * 0.22;
    float spec = pow(max(dot(n, halfVec), 0.0), 28.0) * 0.32;

    vec2 edge = min(vUv, 1.0 - vUv);
    float minEdge = min(edge.x, edge.y);
    float border = smoothstep(0.025, 0.065, minEdge);
    vec3 baseCol = mix(vColor * 0.55 + vec3(0.18), vColor, border);

    vec3 lit = baseCol * (0.28 + 0.72 * diff + backFill) + vec3(spec);
    fragColor = vec4(clamp(lit, 0.0, 1.0), 1.0);
}
"""

            private const val VERTEX_SHADER_ES2 = """#version 100
precision highp float;
attribute vec3 aPos;
attribute vec3 aNormal;
attribute vec3 aColor;
attribute vec2 aUv;

uniform mat4 uMvp;
uniform mat4 uModel;

varying vec3 vNormal;
varying vec3 vColor;
varying vec2 vUv;

void main() {
    gl_Position = uMvp * vec4(aPos, 1.0);
    vNormal = mat3(uModel) * aNormal;
    vColor = aColor;
    vUv = aUv;
}
"""

            private const val FRAGMENT_SHADER_ES2 = """#version 100
precision mediump float;
varying vec3 vNormal;
varying vec3 vColor;
varying vec2 vUv;

uniform float uWireframe;

void main() {
    if (uWireframe > 0.5) {
        gl_FragColor = vec4(vColor, 1.0);
        return;
    }
    vec3 n = normalize(vNormal);
    vec3 lightDir = normalize(vec3(0.55, 0.78, 0.90));
    vec3 viewDir = vec3(0.0, 0.0, 1.0);
    vec3 halfVec = normalize(lightDir + viewDir);

    float diff = max(dot(n, lightDir), 0.0);
    float backFill = max(dot(n, normalize(vec3(-0.6, -0.4, 0.35))), 0.0) * 0.22;
    float spec = pow(max(dot(n, halfVec), 0.0), 28.0) * 0.32;

    vec2 edge = min(vUv, 1.0 - vUv);
    float minEdge = min(edge.x, edge.y);
    float border = smoothstep(0.025, 0.065, minEdge);
    vec3 baseCol = mix(vColor * 0.55 + vec3(0.18), vColor, border);

    vec3 lit = baseCol * (0.28 + 0.72 * diff + backFill) + vec3(spec);
    gl_FragColor = vec4(clamp(lit, 0.0, 1.0), 1.0);
}
"""
        }
    }
}
