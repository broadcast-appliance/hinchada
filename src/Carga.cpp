// ============================================================================
// src/Carga.cpp — ver Carga.hpp
// ============================================================================
#include "Carga.hpp"

#include "Grabado.hpp"

#include <algorithm>
#include <condition_variable>
#include <set>
#include <thread>

namespace hinchada {

int fabricasAuto(int participantes) { return Carga::fabricasPara(participantes); }

Carga::Carga(bool medirSistema) : medirSistema_(medirSistema) {}

int Carga::fabricasPara(int participantes) {
    // Cada fábrica tiene un hilo de red, uno de trabajo (todo lo recibido pasa por ahí:
    // con «todos ven a todos» son decenas de miles de paquetes por segundo) y uno de
    // señalización: de a ~10 participantes por fábrica, entre 4 y 16.
    const int nucleos = static_cast<int>(std::max(2u, std::thread::hardware_concurrency()));
    return std::clamp((participantes + 9) / 10, std::min(4, nucleos / 2), 16);
}

Carga::~Carga() { terminar(); }

bool Carga::preparar(const Opciones& o, std::string& error) {
    ctx_.o = o;
    ctx_.compartido = o.modo == "compartido";
    ctx_.grabado = o.modo == "grabado";
    if (medirSistema_) sistema_ = std::make_unique<Sistema>(std::vector<std::string>{}, "probador");
    red_ = std::make_unique<RedWs>(o.tls);
    emisora_ = std::make_unique<Emisora>(o.videoArchivo, o.audioArchivo, ctx_.grabado, o.voz);
    if (!emisora_->ok(error)) return false;
    if (ctx_.grabado) {
        reproductor_ = Reproductor::abrir(o, error);
        if (!reproductor_) return false;
    }
    if (ctx_.compartido) central_ = std::make_unique<Central>(*emisora_, o.rotuloCapa);
    AjustesRtc a;
    a.compartido = ctx_.compartido;
    a.grabado = reproductor_;
    a.decodificarPct = o.decodificar;
    a.decodificarAudio = o.decodificarAudio;
    a.rotuloCapa = o.rotuloCapa;
    const int n = o.fabricas > 0 ? o.fabricas : fabricasPara(10);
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
            p = ctx_.o.servidor == "gateway"       ? crearGateway(ctx_, a, g, f)
                : ctx_.o.servidor == "integrantes" ? crearIntegrante(ctx_, a, g, f)
                                                   : crearLiveKit(ctx_, a, g, f);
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
    // getStats es caro (cientos de transceptores por conexión): con muchos participantes
    // por proceso, a cada uno se le mide cada «cada» segundos (de a tandas, rotando) y en
    // el medio cuenta su última muestra. Las tasas usan el tiempo real entre lecturas.
    const std::size_t cada = std::max<std::size_t>(1, (ps.size() + 29) / 30);
    ++ronda_;
    std::vector<std::shared_ptr<Participante>> aMedir;
    for (std::size_t i = 0; i < ps.size(); ++i)
        if (i % cada == ronda_ % cada) aMedir.push_back(ps[i]);
    for (auto& p : aMedir)
        p->medir([j](MuestraParticipante m) {
            std::lock_guard<std::mutex> l(j->mu);
            j->listas.push_back(std::move(m));
            j->cv.notify_one();
        });
    {
        std::unique_lock<std::mutex> l(j->mu);
        j->cv.wait_for(l, std::chrono::milliseconds(800), [&] { return j->listas.size() >= aMedir.size(); });
        mt.participantes = j->listas;
    }
    // Los que no contestaron a tiempo (su hilo de señalización está muy cargado):
    // cuentan con su última muestra (marcada), no como si no existieran.
    std::set<std::string> llegaron, pedidos;
    for (const auto& p : aMedir) pedidos.insert(p->identidad());
    for (const auto& m : mt.participantes) {
        llegaron.insert(m.identidad);
        ultimas_[m.identidad] = m;
    }
    for (const auto& p : ps) {
        if (llegaron.count(p->identidad())) continue;
        MuestraParticipante m;
        const auto it = ultimas_.find(p->identidad());
        if (it != ultimas_.end()) m = it->second;
        m.identidad = p->identidad();
        if (m.estado.empty()) m.estado = "sin-respuesta";
        if (pedidos.count(p->identidad())) {
            m.error = "sin muestra a tiempo (hilo de señalización saturado)";
            ++mt.totales.sinRespuesta;
        }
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
    // Lo recibido y descartado sin decodificar (--decodificar < 100) no sale en getStats
    // como cuadros: se cuenta en el decodificador nulo y se suma a los recibidos.
    {
        const std::uint64_t d = Fabrica::descartados();
        if (dt > 0.1 && d >= descartados_) mt.totales.fpsRecibidos += static_cast<double>(d - descartados_) / dt;
        descartados_ = d;
    }
    // Modo grabado: saltos al próximo cuadro clave (pedidos del servidor) y cambios de tasa.
    {
        const std::uint64_t sa = Reproductor::saltosClave(), ca = Reproductor::cambiosTasa();
        mt.totales.saltosClave = static_cast<std::int64_t>(sa - saltos_);
        mt.totales.cambiosTasa = static_cast<std::int64_t>(ca - cambios_);
        saltos_ = sa;
        cambios_ = ca;
        double p50 = -1, p95 = -1, maximo = -1;
        if (Reproductor::ritmo(p50, p95, maximo)) {
            mt.totales.ritmoP50Ms = p50;
            mt.totales.ritmoP95Ms = p95;
            mt.totales.ritmoMaxMs = maximo;
        }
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
    reproductor_.reset();
    red_.reset();
    emisora_.reset();
}

} // namespace hinchada
