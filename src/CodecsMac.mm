// ============================================================================
// src/CodecsMac.mm — codecs de video de macOS
//
// La libwebrtc que usamos (Shiguredo) viene sin OpenH264: con las fábricas de
// plantilla solo hay VP8/VP9/AV1. En macOS el SDK de Objective-C suma H.264 por
// VideoToolbox (en el hardware de la Mac), como Safari: así se puede publicar
// H.264 si el servidor o el perfil lo piden.
// ============================================================================
#include "CodecsMac.hpp"

#import "components/video_codec/RTCDefaultVideoDecoderFactory.h"
#import "components/video_codec/RTCDefaultVideoEncoderFactory.h"
#include "sdk/objc/native/api/video_decoder_factory.h"
#include "sdk/objc/native/api/video_encoder_factory.h"

namespace hinchada {

std::unique_ptr<webrtc::VideoEncoderFactory> codificadoresMac() {
    return webrtc::ObjCToNativeVideoEncoderFactory([[RTCDefaultVideoEncoderFactory alloc] init]);
}

std::unique_ptr<webrtc::VideoDecoderFactory> decodificadoresMac() {
    return webrtc::ObjCToNativeVideoDecoderFactory([[RTCDefaultVideoDecoderFactory alloc] init]);
}

} // namespace hinchada

// ============================================================================
// H264VT — VideoToolbox directo para `hinchada grabar`
// ============================================================================

#include "Generadores.hpp"

#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>

#include <cstring>

namespace hinchada {

struct H264VT::Impl {
    VTCompressionSessionRef sesion = nullptr;
    int ancho = 0, alto = 0, fps = 30;
    // Lo que entregó el último cuadro (el callback corre adentro de CompleteFrames).
    std::vector<std::uint8_t> salida;
    bool clave = false, listo = false;
    OSStatus estado = noErr;

    ~Impl() {
        if (sesion) {
            VTCompressionSessionInvalidate(sesion);
            CFRelease(sesion);
        }
    }

    static void listoCb(void* yo, void*, OSStatus st, VTEncodeInfoFlags, CMSampleBufferRef m) {
        auto* d = static_cast<Impl*>(yo);
        d->listo = true;
        d->estado = st;
        d->salida.clear();
        if (st != noErr || !m) return;
        bool clave = true;
        CFArrayRef adj = CMSampleBufferGetSampleAttachmentsArray(m, false);
        if (adj && CFArrayGetCount(adj) > 0) {
            auto dic = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(adj, 0));
            CFBooleanRef noSync = nullptr;
            if (CFDictionaryGetValueIfPresent(dic, kCMSampleAttachmentKey_NotSync, reinterpret_cast<const void**>(&noSync)))
                clave = !CFBooleanGetValue(noSync);
        }
        d->clave = clave;
        static const std::uint8_t kInicio[4] = {0, 0, 0, 1};
        CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(m);
        int largoNal = 4;
        size_t cuantos = 0;
        CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 0, nullptr, nullptr, &cuantos, &largoNal);
        if (clave)
            for (size_t i = 0; i < cuantos; ++i) {
                const uint8_t* p = nullptr;
                size_t n = 0;
                if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, i, &p, &n, nullptr, nullptr) == noErr) {
                    d->salida.insert(d->salida.end(), kInicio, kInicio + 4);
                    d->salida.insert(d->salida.end(), p, p + n);
                }
            }
        CMBlockBufferRef bloque = CMSampleBufferGetDataBuffer(m);
        const size_t total = CMBlockBufferGetDataLength(bloque);
        std::vector<std::uint8_t> avcc(total);
        CMBlockBufferCopyDataBytes(bloque, 0, total, avcc.data());
        for (size_t i = 0; i + static_cast<size_t>(largoNal) <= total;) {
            size_t n = 0;
            for (int b = 0; b < largoNal; ++b) n = (n << 8) | avcc[i + static_cast<size_t>(b)];
            i += static_cast<size_t>(largoNal);
            if (i + n > total) break;
            d->salida.insert(d->salida.end(), kInicio, kInicio + 4);
            d->salida.insert(d->salida.end(), avcc.begin() + static_cast<long>(i), avcc.begin() + static_cast<long>(i + n));
            i += n;
        }
    }
};

namespace {
void poner(VTCompressionSessionRef s, CFStringRef k, CFTypeRef v) {
    VTSessionSetProperty(s, k, v);
}
CFNumberRef numero(int v) { return CFNumberCreate(nullptr, kCFNumberIntType, &v); }
CFNumberRef numero(double v) { return CFNumberCreate(nullptr, kCFNumberDoubleType, &v); }
} // namespace

H264VT::H264VT() : d_(std::make_unique<Impl>()) {}
H264VT::~H264VT() = default;

bool H264VT::abrir(int ancho, int alto, int fps, std::string& error) {
    d_->ancho = ancho;
    d_->alto = alto;
    d_->fps = fps;
    if (@available(macOS 12.0, *)) {
    } else {
        error = "H.264 a QP fijo pide macOS 12 o más nuevo (VideoToolbox)";
        return false;
    }
    // El control de tasa de baja latencia: el único con el que VideoToolbox acepta el QP
    // de cada cuadro (kVTEncodeFrameOptionKey_BaseFrameQP).
    NSDictionary* especificacion = @{(id)kVTVideoEncoderSpecification_EnableLowLatencyRateControl : @YES};
    const OSStatus st = VTCompressionSessionCreate(nullptr, ancho, alto, kCMVideoCodecType_H264,
                                                   (__bridge CFDictionaryRef)especificacion, nullptr, nullptr,
                                                   &Impl::listoCb, d_.get(), &d_->sesion);
    if (st != noErr || !d_->sesion) {
        error = "VideoToolbox no abrió una sesión H.264 (" + std::to_string(st) + ")";
        return false;
    }
    VTCompressionSessionRef s = d_->sesion;
    poner(s, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    poner(s, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_H264_ConstrainedBaseline_AutoLevel);
    poner(s, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    // Sin referencias de largo plazo propias (el modo de baja latencia las usa: marca
    // cuadros a mano con MMCO): las de largo plazo las pone el normalizador (H264Lazo).
    poner(s, kVTCompressionPropertyKey_EnableLTR, kCFBooleanFalse);
    CFNumberRef n = numero(static_cast<double>(fps));
    poner(s, kVTCompressionPropertyKey_ExpectedFrameRate, n);
    CFRelease(n);
    n = numero(1000000);
    poner(s, kVTCompressionPropertyKey_MaxKeyFrameInterval, n);
    CFRelease(n);
    n = numero(100000.0);
    poner(s, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, n);
    CFRelease(n);
    CFTypeRef soporta = nullptr;
    if (VTSessionCopyProperty(s, kVTCompressionPropertyKey_SupportsBaseFrameQP, nullptr, &soporta) != noErr || !soporta ||
        !CFBooleanGetValue(static_cast<CFBooleanRef>(soporta))) {
        if (soporta) CFRelease(soporta);
        error = "VideoToolbox no acepta el QP de cada cuadro (BaseFrameQP) en esta máquina";
        return false;
    }
    CFRelease(soporta);
    VTCompressionSessionPrepareToEncodeFrames(s);
    return true;
}

bool H264VT::codificar(const CuadroI420& c, std::int64_t i, bool clave, int qp, std::vector<std::uint8_t>& annexB,
                       bool& esClave, std::string& error) {
    CVPixelBufferRef pb = nullptr;
    NSDictionary* atributos = @{(id)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    if (CVPixelBufferCreate(nullptr, c.ancho, c.alto, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                            (__bridge CFDictionaryRef)atributos, &pb) != kCVReturnSuccess) {
        error = "no se pudo crear el búfer de VideoToolbox";
        return false;
    }
    CVPixelBufferLockBaseAddress(pb, 0);
    auto* y = static_cast<std::uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 0));
    const size_t sy = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    for (int f = 0; f < c.alto; ++f) std::memcpy(y + static_cast<size_t>(f) * sy, &c.y[static_cast<size_t>(f) * c.ancho], static_cast<size_t>(c.ancho));
    auto* uv = static_cast<std::uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 1));
    const size_t suv = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    const int cw = c.ancho / 2;
    for (int f = 0; f < c.alto / 2; ++f) {
        std::uint8_t* fila = uv + static_cast<size_t>(f) * suv;
        for (int x = 0; x < cw; ++x) {
            fila[2 * x] = c.u[static_cast<size_t>(f) * cw + x];
            fila[2 * x + 1] = c.v[static_cast<size_t>(f) * cw + x];
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    NSMutableDictionary* props = [NSMutableDictionary dictionary];
    if (@available(macOS 12.0, *)) props[(id)kVTEncodeFrameOptionKey_BaseFrameQP] = @(qp);
    if (clave) props[(id)kVTEncodeFrameOptionKey_ForceKeyFrame] = @YES;
    d_->listo = false;
    const OSStatus st = VTCompressionSessionEncodeFrame(d_->sesion, pb, CMTimeMake(i, d_->fps), CMTimeMake(1, d_->fps),
                                                        (__bridge CFDictionaryRef)props, nullptr, nullptr);
    CVPixelBufferRelease(pb);
    if (st != noErr) {
        error = "VideoToolbox no codificó el cuadro " + std::to_string(i) + " (" + std::to_string(st) + ")";
        return false;
    }
    VTCompressionSessionCompleteFrames(d_->sesion, kCMTimeInvalid);
    if (!d_->listo || d_->estado != noErr || d_->salida.empty()) {
        error = "VideoToolbox no entregó el cuadro " + std::to_string(i);
        return false;
    }
    annexB.swap(d_->salida);
    esClave = d_->clave;
    return true;
}

} // namespace hinchada
