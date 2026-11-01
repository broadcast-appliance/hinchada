// ============================================================================
// src/Carga.cpp — ver Carga.hpp
// ============================================================================
#include "Carga.hpp"

#include <algorithm>
#include <condition_variable>
#include <thread>

namespace hinchada {

Carga::Carga(bool medirSistema) : medirSistema_(medirSistema) {}

Carga::~Carga() { terminar(); }

bool Carga::preparar(const Opciones& o, std::string& error) {
    ctx_.o = o;
    ctx_.compartido = o.modo == "compartido";
    if (medirSistema_) sistema_ = std::make_unique<Sistema>(std::vector<std::string>{}, "probador");
    red_ = std::make_unique<RedWs>(o.tls);
    emisora_ = std::make_unique<Emisora>(o.videoArchivo, o.audioArchivo);
    if (!emisora_->ok(error)) return false;
    if (ctx_.compartido) central_ = std::make_unique<Central>(*emisora_);
    AjustesRtc a;
    a.compartido = ctx_.compartido;
    a.decodificarPct = o.decodificar;
    a.decodificarAudio = o.decodificarAudio;
    const int nucleos = static_cast<int>(std::max(2u, std::thread::hardware_concurrency()));
    const int n = o.fabricas > 0 ? o.fabricas : std::clamp(nucleos / 2, 1, 4);
    for (int i = 0; i < n; ++i) {
        fabricas_.push_back(std::make_unique<Fabrica>(i, a, central_.get()));
        if (!fabricas_.back()->ok()) {
            error = "no se pudo crear la PeerConnectionFactory";
            return false;
        }
    }
    ctx_.red = red_.get();
    ctx_.emisora = emisora_.get();
    tSenal_ = std::chrono::steady_clock::now();
    return true;
}

void Carga::agregar(const std::vector<Asignado>& as) {
    for (const Asignado& a : as) {
        Grupo g;
        bool hay = false;
        for (const Grupo& x : ctx_.o.grupos)
            if (x.nombre == a.grupo) {
                g = x;
                hay = true;
            }
        if (!hay && !ctx_.o.grupos.empty()) g = ctx_.o.grupos.front();
        std::shared_ptr<Participante> p;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (terminado_) return;
            Fabrica& f = *fabricas_[participantes_.size() % fabricas_.size()];
            p = ctx_.o.servidor == "gateway" ? crearGateway(ctx_, a, g, f) : crearLiveKit(ctx_, a, g, f);
            participantes_.push_back(p);
        }
        p->arrancar();
    }
}

MuestraTrabajador Carga::medir() {
    MuestraTrabajador mt;
    mt.t = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::vector<std::shared_ptr<Participante>> ps;
    {
        std::lock_guard<std::mutex> l(mu_);
        ps = participantes_;
    }
    struct Junta {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<MuestraParticipante> listas;
    };
    auto j = std::make_shared<Junta>();
    for (auto& p : ps)
        p->medir([j](MuestraParticipante m) {
            std::lock_guard<std::mutex> l(j->mu);
            j->listas.push_back(std::move(m));
            j->cv.notify_one();
        });
    {
        std::unique_lock<std::mutex> l(j->mu);
        j->cv.wait_for(l, std::chrono::milliseconds(800), [&] { return j->listas.size() >= ps.size(); });
        mt.participantes = j->listas;
    }
    // Los que no contestaron a tiempo (hilo de señalización muy cargado) cuentan igual.
    for (std::size_t i = mt.participantes.size(); i < ps.size(); ++i) {
        MuestraParticipante m;
        m.estado = "sin-respuesta";
        mt.participantes.push_back(m);
    }
    for (const auto& m : mt.participantes) mt.totales.sumar(m);
    const auto ahora = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(ahora - tSenal_).count();
    if (red_ && dt > 0.1) {
        const auto e = red_->bytesEntrada(), s = red_->bytesSalida();
        mt.totales.senalEntradaKbps = static_cast<double>(e - senalEntrada_) * 8 / 1000 / dt;
        mt.totales.senalSalidaKbps = static_cast<double>(s - senalSalida_) * 8 / 1000 / dt;
        senalEntrada_ = e;
        senalSalida_ = s;
        tSenal_ = ahora;
    }
    if (sistema_) mt.sistema = sistema_->medir();
    return mt;
}

void Carga::terminar() {
    std::vector<std::shared_ptr<Participante>> ps;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (terminado_) return;
        terminado_ = true;
        ps.swap(participantes_);
    }
    auto faltan = std::make_shared<std::atomic<int>>(static_cast<int>(ps.size()));
    for (auto& p : ps) p->salir([faltan] { --*faltan; });
    const auto hasta = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (*faltan > 0 && std::chrono::steady_clock::now() < hasta) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    // Que el aviso de salida llegue antes de cortar los sockets.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    // Cerrados ya (salir); al soltarlos, los proxies de libwebrtc pasan al hilo de cada fábrica.
    ps.clear();
    for (auto& fab : fabricas_) fab->senal()->BlockingCall([] {}); // vacía lo pendiente
    if (emisora_) emisora_->parar();
    central_.reset();
    fabricas_.clear();
    red_.reset();
    emisora_.reset();
}

} // namespace hinchada
