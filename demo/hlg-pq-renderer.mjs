import {videoOutputSize} from './video-output-canvas.mjs';

const VERTEX = `#version 300 es
out vec2 uv;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
  uv = vec2(p.x, 1.0 - p.y);
}`;

const FRAGMENT = `#version 300 es
precision highp float;
uniform highp sampler2D videoFrame;
uniform bool referenceCurve;
in vec2 uv;
out vec4 color;

vec3 inverseHlg(vec3 x) {
  return mix(x * x / 3.0, exp((x - 1.00429347) / 0.17883277) + 0.02372241,
             greaterThan(x, vec3(0.5)));
}

float classicLuminanceGain(float y) {
  // XCode6's inverse circular/exponential blend, expressed directly as a gain.
  const float a = 1.0 - exp(-0.5);
  float circular = (2.0 + 2.1 * y) / (3.1 + sqrt(9.61 - 4.2 * y - 4.41 * y * y));
  float exponential = y < 0.0001 ? 2.0 * a : -2.0 * log(1.0 - a * y) / y;
  float weight = clamp(1.0 + log2(max(y, 1.0 / 65536.0)) / 16.0, 0.0, 1.0);
  return mix(exponential, circular, weight * weight);
}

vec3 encodePq(vec3 linear) {
  vec3 p = pow(clamp(linear, 0.0, 1.0) * 0.1, vec3(2610.0 / 16384.0));
  return pow((3424.0 / 4096.0 + (2413.0 / 128.0) * p) /
             (1.0 + (2392.0 / 128.0) * p), vec3(2523.0 / 32.0));
}

void main() {
  vec3 scene = inverseHlg(clamp(texture(videoFrame, uv).rgb, 0.0, 1.0));
  float y = dot(scene, vec3(0.2627, 0.6780, 0.0593));
  // Reference OOTF at 1000 cd/m²: system gamma 1.2 and zero display black.
  float gain = referenceCurve ? pow(y, 0.2) : classicLuminanceGain(y);
  color = vec4(encodePq(scene * gain), 1.0);
}`;

function attachShader(gl, program, type, source) {
  const shader = gl.createShader(type);
  gl.shaderSource(shader, source);
  gl.compileShader(shader);
  if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
    throw new Error(gl.getShaderInfoLog(shader));
  }
  gl.attachShader(program, shader);
  gl.deleteShader(shader);
}

export class HlgPqRenderer {
  constructor({video, canvas, onError, onFirstFrame}) {
    this.video = video;
    this.canvas = canvas;
    this.onError = onError;
    this.onFirstFrame = onFirstFrame;
    this.enabled = false;
    this.curve = 'reference';
    this.frameRequest = null;
    this.gl = null;
    this.listeners = new Set();
    video.addEventListener('loadeddata', () => this.present());
    video.addEventListener('seeked', () => this.present());
    video.addEventListener('play', () => this.schedule());
  }

  get activeCanvas() { return this.canvas.hidden ? null : this.canvas; }
  get hasActivePresentation() { return this.activeCanvas !== null; }

  onRenderedFrame(listener) {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  setEnabled(enabled, curve = 'reference') {
    if (enabled === this.enabled && (!enabled || curve === this.curve)) return;
    this.enabled = enabled;
    this.curve = curve;
    if (!enabled) {
      if (this.frameRequest !== null) this.video.cancelVideoFrameCallback(this.frameRequest);
      this.frameRequest = null;
      this.canvas.hidden = true;
      return;
    }
    try {
      if (typeof VideoFrame !== 'function' || !this.video.requestVideoFrameCallback) {
        throw new Error('WebCodecs VideoFrame / video frame callbacks are unavailable');
      }
      if (!this.gl) this.initialize();
      this.present();
      this.schedule();
    } catch (error) {
      this.fail(error);
    }
  }

  initialize() {
    const gl = this.canvas.getContext('webgl2', {
      alpha: true, antialias: false, preserveDrawingBuffer: true,
    });
    if (!gl?.drawingBufferStorage || !gl.getExtension('EXT_color_buffer_float')) {
      throw new Error('WebGL2 RGBA16F drawing buffer is unavailable');
    }
    gl.drawingBufferColorSpace = 'rec2100-pq';
    if (gl.drawingBufferColorSpace !== 'rec2100-pq') {
      throw new Error('Rec.2100 PQ drawing buffer is unavailable');
    }
    const program = gl.createProgram();
    attachShader(gl, program, gl.VERTEX_SHADER, VERTEX);
    attachShader(gl, program, gl.FRAGMENT_SHADER, FRAGMENT);
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
      throw new Error(gl.getProgramInfoLog(program));
    }
    gl.useProgram(program);
    this.referenceCurve = gl.getUniformLocation(program, 'referenceCurve');
    gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.pixelStorei(gl.UNPACK_COLORSPACE_CONVERSION_WEBGL, gl.NONE);
    this.gl = gl;
  }

  present(mediaTime = this.video.currentTime) {
    const {video, canvas, gl} = this;
    if (!this.enabled || video.seeking || video.readyState < 2 ||
        video.videoWidth === 0 || video.videoHeight === 0) return;
    try {
      const frame = new VideoFrame(video, {timestamp: Math.round(mediaTime * 1_000_000)});
      const {primaries, transfer, matrix} = frame.colorSpace;
      frame.close();
      if (primaries !== 'bt2020' || transfer !== 'hlg' || matrix !== 'bt2020-ncl') {
        canvas.hidden = true;
        return;
      }
      const [width, height] = videoOutputSize(video);
      const resized = canvas.width !== width || canvas.height !== height ||
        !this.bufferConfigured;
      if (resized) {
        canvas.width = width;
        canvas.height = height;
        gl.drawingBufferStorage(gl.RGBA16F, width, height);
        gl.viewport(0, 0, width, height);
        this.bufferConfigured = true;
      }
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA16F, gl.RGBA, gl.HALF_FLOAT, video);
      gl.uniform1i(this.referenceCurve, this.curve === 'reference' ? 1 : 0);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
      const first = canvas.hidden;
      if (first || resized) {
        const error = gl.getError();
        if (error !== gl.NO_ERROR) throw new Error(`WebGL 0x${error.toString(16)}`);
      }
      canvas.hidden = false;
      if (first) this.onFirstFrame();
      for (const listener of this.listeners) listener({source: canvas, mediaTime});
    } catch (error) {
      this.fail(error);
    }
  }

  schedule() {
    if (!this.enabled || this.frameRequest !== null || this.video.ended) return;
    this.frameRequest = this.video.requestVideoFrameCallback((_now, {mediaTime}) => {
      this.frameRequest = null;
      this.present(mediaTime);
      this.schedule();
    });
  }

  fail(error) {
    this.setEnabled(false);
    this.onError(error);
  }
}
