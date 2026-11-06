// ============================================================================
// src/H264Lazo.cpp — ver H264Lazo.hpp
// ============================================================================
#include "H264Lazo.hpp"

namespace hinchada::h264 {
namespace {

class Lector {
   public:
    explicit Lector(const std::vector<std::uint8_t>& d, std::size_t desdeByte = 0) : d_(d), pos_(desdeByte * 8) {}
    bool fin() const { return pos_ >= d_.size() * 8; }
    std::size_t pos() const { return pos_; }
    std::uint32_t bit() {
        if (fin()) {
            mal_ = true;
            return 0;
        }
        const std::uint32_t b = (d_[pos_ / 8] >> (7 - pos_ % 8)) & 1;
        ++pos_;
        return b;
    }
    std::uint32_t u(int n) {
        std::uint32_t v = 0;
        for (int i = 0; i < n; ++i) v = (v << 1) | bit();
        return v;
    }
    std::uint32_t ue() {
        int ceros = 0;
        while (bit() == 0 && !mal_)
            if (++ceros > 31) {
                mal_ = true;
                return 0;
            }
        return ((1u << ceros) - 1) + u(ceros);
    }
    std::int32_t se() {
        const std::uint32_t k = ue();
        return (k & 1) ? static_cast<std::int32_t>((k + 1) / 2) : -static_cast<std::int32_t>(k / 2);
    }
    bool mal() const { return mal_; }

   private:
    const std::vector<std::uint8_t>& d_;
    std::size_t pos_;
    bool mal_ = false;
};

class Escritor {
   public:
    void bit(std::uint32_t b) {
        if (n_ % 8 == 0) d_.push_back(0);
        if (b) d_.back() |= static_cast<std::uint8_t>(0x80 >> (n_ % 8));
        ++n_;
    }
    void u(int n, std::uint32_t v) {
        for (int i = n - 1; i >= 0; --i) bit((v >> i) & 1);
    }
    void ue(std::uint32_t v) {
        const std::uint32_t x = v + 1;
        int bits = 0;
        while ((x >> bits) > 1) ++bits;
        u(bits, 0);
        u(bits + 1, x);
    }
    void se(std::int32_t v) { ue(v > 0 ? static_cast<std::uint32_t>(2 * v - 1) : static_cast<std::uint32_t>(-2 * v)); }
    void cola() { // rbsp_trailing_bits
        bit(1);
        while (n_ % 8) bit(0);
    }
    std::vector<std::uint8_t>& datos() { return d_; }

   private:
    std::vector<std::uint8_t> d_;
    std::size_t n_ = 0;
};

/// El último bit en 1 del RBSP (el rbsp_stop_one_bit): los datos van hasta antes de él.
std::size_t bitDeParada(const std::vector<std::uint8_t>& d) {
    for (std::size_t i = d.size(); i-- > 0;)
        if (d[i])
            for (int b = 0; b < 8; ++b)
                if (d[i] & (1 << b)) return i * 8 + (7 - b);
    return 0;
}

void conInicio(std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& nal) {
    static const std::uint8_t kInicio[4] = {0, 0, 0, 1};
    out.insert(out.end(), kInicio, kInicio + 4);
    out.insert(out.end(), nal.begin(), nal.end());
}

} // namespace

std::vector<std::uint8_t> desescapar(const std::uint8_t* p, std::size_t n) {
    std::vector<std::uint8_t> r;
    r.reserve(n);
    int ceros = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (ceros >= 2 && p[i] == 3) {
            ceros = 0;
            continue;
        }
        r.push_back(p[i]);
        ceros = p[i] == 0 ? ceros + 1 : 0;
    }
    return r;
}

std::vector<std::uint8_t> escapar(const std::vector<std::uint8_t>& rbsp) {
    std::vector<std::uint8_t> r;
    r.reserve(rbsp.size() + rbsp.size() / 64 + 4);
    int ceros = 0;
    for (std::uint8_t b : rbsp) {
        if (ceros >= 2 && b <= 3) {
            r.push_back(3);
            ceros = 0;
        }
        r.push_back(b);
        ceros = b == 0 ? ceros + 1 : 0;
    }
    return r;
}

std::vector<std::vector<std::uint8_t>> partirAnnexB(const std::uint8_t* p, std::size_t n) {
    std::vector<std::vector<std::uint8_t>> nals;
    std::size_t i = 0, inicio = std::string::npos;
    while (i + 3 <= n) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            if (inicio != std::string::npos) {
                std::size_t fin = i;
                while (fin > inicio && p[fin - 1] == 0) --fin; // el cero del código de 4 bytes
                nals.emplace_back(p + inicio, p + fin);
            }
            i += 3;
            inicio = i;
            continue;
        }
        ++i;
    }
    if (inicio != std::string::npos && inicio < n) nals.emplace_back(p + inicio, p + n);
    return nals;
}

bool Normalizador::leerSps(const std::vector<std::uint8_t>& rbsp, std::vector<std::uint8_t>& nuevo, std::string& error) {
    Lector l(rbsp, 1);
    const std::uint32_t perfil = l.u(8);
    l.u(8); // constraint flags
    const std::uint32_t nivel = l.u(8);
    if (perfil != 66 && perfil != 77) {
        error = "SPS de perfil " + std::to_string(perfil) + " (se espera baseline)";
        return false;
    }
    Sps s;
    s.id = static_cast<int>(l.ue());
    s.log2MaxFrameNum = static_cast<int>(l.ue()) + 4;
    s.pocType = static_cast<int>(l.ue());
    if (s.pocType == 0) {
        s.log2MaxPocLsb = static_cast<int>(l.ue()) + 4;
    } else if (s.pocType == 1) {
        s.deltaPicOrderAlwaysZero = l.bit();
        l.se();
        l.se();
        s.numRefFramesInPocCycle = static_cast<int>(l.ue());
        for (int i = 0; i < s.numRefFramesInPocCycle; ++i) l.se();
    }
    s.numRefFrames = static_cast<int>(l.ue());
    l.bit(); // gaps_in_frame_num_value_allowed_flag
    const std::uint32_t anchoMbs = l.ue() + 1, altoMapa = l.ue() + 1;
    const std::uint32_t soloCuadros = l.bit();
    if (!soloCuadros) {
        error = "SPS entrelazado";
        return false;
    }
    const std::uint32_t direct8x8 = l.bit();
    const std::uint32_t recorte = l.bit();
    std::uint32_t rec[4] = {0, 0, 0, 0};
    if (recorte)
        for (auto& r : rec) r = l.ue();
    // VUI: se copia lo que hay, en rango de TV y con bitstream_restriction propia.
    struct {
        bool aspecto = false, overscan = false, senal = false, color = false, croma = false, tiempo = false, picStruct = false;
        std::uint32_t idcAspecto = 0, sarW = 0, sarH = 0, overscanOk = 0, formato = 5, prim = 2, transf = 2, matriz = 2,
                      cromaTop = 0, cromaBot = 0, unidades = 0, escala = 0, fijo = 0;
    } v;
    if (l.bit()) {
        if ((v.aspecto = l.bit())) {
            v.idcAspecto = l.u(8);
            if (v.idcAspecto == 255) {
                v.sarW = l.u(16);
                v.sarH = l.u(16);
            }
        }
        if ((v.overscan = l.bit())) v.overscanOk = l.bit();
        if ((v.senal = l.bit())) {
            v.formato = l.u(3);
            l.bit(); // video_full_range_flag: se escribe 0
            if ((v.color = l.bit())) {
                v.prim = l.u(8);
                v.transf = l.u(8);
                v.matriz = l.u(8);
            }
        }
        if ((v.croma = l.bit())) {
            v.cromaTop = l.ue();
            v.cromaBot = l.ue();
        }
        if ((v.tiempo = l.bit())) {
            v.unidades = l.u(32);
            v.escala = l.u(32);
            v.fijo = l.bit();
        }
        const bool nalHrd = l.bit();
        if (nalHrd) {
            error = "SPS con HRD (no soportado)";
            return false;
        }
        const bool vclHrd = l.bit();
        if (vclHrd) {
            error = "SPS con HRD (no soportado)";
            return false;
        }
        v.picStruct = l.bit();
        // bitstream_restriction: se descarta (se escribe la propia).
    }
    if (l.mal()) {
        error = "SPS cortado";
        return false;
    }
    sps_ = s;
    anchoMbs_ = static_cast<int>(anchoMbs);
    altoMbs_ = static_cast<int>(altoMapa);
    haySps_ = true;

    Escritor w;
    w.u(8, 0x67); // nal_ref_idc 3, tipo 7
    w.u(8, 66);
    w.u(8, 0xE0); // constraint_set0/1/2: constrained baseline (42e0..)
    w.u(8, nivel);
    w.ue(static_cast<std::uint32_t>(s.id));
    w.ue(kLog2MaxFrameNum - 4);
    w.ue(2); // pic_order_cnt_type 2
    w.ue(2); // max_num_ref_frames: el IDR de largo plazo + el anterior
    w.bit(0);
    w.ue(anchoMbs - 1);
    w.ue(altoMapa - 1);
    w.bit(1);
    w.bit(direct8x8);
    w.bit(recorte);
    if (recorte)
        for (auto r : rec) w.ue(r);
    w.bit(1); // vui
    w.bit(v.aspecto);
    if (v.aspecto) {
        w.u(8, v.idcAspecto);
        if (v.idcAspecto == 255) {
            w.u(16, v.sarW);
            w.u(16, v.sarH);
        }
    }
    w.bit(v.overscan);
    if (v.overscan) w.bit(v.overscanOk);
    w.bit(1); // video_signal_type_present_flag
    w.u(3, v.formato);
    w.bit(0); // rango de TV (16..235): lo que generamos
    w.bit(v.color);
    if (v.color) {
        w.u(8, v.prim);
        w.u(8, v.transf);
        w.u(8, v.matriz);
    }
    w.bit(v.croma);
    if (v.croma) {
        w.ue(v.cromaTop);
        w.ue(v.cromaBot);
    }
    w.bit(v.tiempo);
    if (v.tiempo) {
        w.u(32, v.unidades);
        w.u(32, v.escala);
        w.bit(v.fijo);
    }
    w.bit(0); // nal_hrd
    w.bit(0); // vcl_hrd
    w.bit(v.picStruct);
    w.bit(1); // bitstream_restriction_flag
    w.bit(1); // motion_vectors_over_pic_boundaries_flag
    w.ue(0);  // max_bytes_per_pic_denom
    w.ue(0);  // max_bits_per_mb_denom
    w.ue(15); // log2_max_mv_length_horizontal
    w.ue(15); // log2_max_mv_length_vertical
    w.ue(0);  // max_num_reorder_frames: sin reordenar (sale apenas se decodifica)
    w.ue(2);  // max_dec_frame_buffering
    w.cola();
    nuevo = escapar(w.datos());
    return true;
}

bool Normalizador::leerPps(const std::vector<std::uint8_t>& rbsp, std::string& error) {
    Lector l(rbsp, 1);
    Pps p;
    p.id = static_cast<int>(l.ue());
    l.ue(); // sps id
    p.cabac = l.bit();
    p.bottomFieldPicOrder = l.bit();
    p.numSliceGroups = static_cast<int>(l.ue()) + 1;
    if (p.numSliceGroups != 1) {
        error = "PPS con grupos de slices (FMO)";
        return false;
    }
    l.ue(); // num_ref_idx_l0_default_active_minus1
    l.ue(); // l1
    p.weightedPred = l.bit();
    l.u(2);
    l.se();
    l.se();
    l.se();
    p.deblockingControl = l.bit();
    l.bit(); // constrained_intra_pred
    p.redundantPicCnt = l.bit();
    if (l.mal()) {
        error = "PPS cortado";
        return false;
    }
    if (p.cabac || p.weightedPred || p.redundantPicCnt) {
        error = "PPS con CABAC, predicción ponderada o redundancia (se espera baseline)";
        return false;
    }
    pps_ = p;
    hayPps_ = true;
    return true;
}

bool Normalizador::slice(const std::vector<std::uint8_t>& rbsp, Rol rol, int idrId, std::vector<std::uint8_t>& nuevo,
                         std::string& error) const {
    const int tipoNal = rbsp[0] & 0x1f;
    const int refIdc = (rbsp[0] >> 5) & 3;
    const bool idr = tipoNal == 5;
    if (idr != (rol != Rol::P)) {
        error = idr ? "vino un IDR donde iba un cuadro P" : "vino un cuadro P donde iba un IDR";
        return false;
    }
    Lector l(rbsp, 1);
    const std::uint32_t primerMb = l.ue();
    const std::uint32_t tipo = l.ue() % 5;
    l.ue(); // pps id
    l.u(sps_.log2MaxFrameNum);
    if (idr) l.ue(); // idr_pic_id
    if (sps_.pocType == 0) {
        l.u(sps_.log2MaxPocLsb);
        if (pps_.bottomFieldPicOrder) l.se();
    } else if (sps_.pocType == 1 && !sps_.deltaPicOrderAlwaysZero) {
        l.se();
        if (pps_.bottomFieldPicOrder) l.se();
    }
    bool override = false;
    std::uint32_t numRefIdx = 0;
    if (tipo == 0) { // P
        override = l.bit();
        if (override) numRefIdx = l.ue();
        if (l.bit()) {
            error = "el codificador reordenó la lista de referencias (no soportado)";
            return false;
        }
    } else if (tipo != 2) {
        error = "slice de tipo " + std::to_string(tipo) + " (solo I y P)";
        return false;
    }
    if (refIdc == 0) {
        error = "cuadro que no es referencia (se esperan todos referencia)";
        return false;
    }
    if (idr) {
        l.bit();
        l.bit();
    } else if (l.bit()) {
        error = "el codificador marcó referencias a mano (MMCO; no soportado)";
        return false;
    }
    const std::int32_t qp = l.se();
    std::uint32_t desbloqueo = 0;
    std::int32_t alfa = 0, beta = 0;
    if (pps_.deblockingControl) {
        desbloqueo = l.ue();
        if (desbloqueo != 1) {
            alfa = l.se();
            beta = l.se();
        }
    }
    if (l.mal()) {
        error = "cabecera de slice cortada";
        return false;
    }
    if (primerMb != 0) {
        error = "más de un slice por cuadro (no soportado)";
        return false;
    }
    const std::size_t desde = l.pos(), hasta = bitDeParada(rbsp);

    Escritor w;
    w.u(8, rbsp[0]);
    w.ue(0);              // first_mb_in_slice
    w.ue(idr ? 2 : 0);    // I o P
    w.ue(0);              // pps
    w.u(kLog2MaxFrameNum, 0); // frame_num: 0 en el IDR; en los P se pone al mandar
    if (idr) w.ue(static_cast<std::uint32_t>(idrId) & 0xffff);
    if (tipo == 0) {
        w.bit(override);
        if (override) w.ue(numRefIdx);
        w.bit(0); // ref_pic_list_modification_flag_l0
    }
    if (idr) {
        w.bit(0);                       // no_output_of_prior_pics_flag
        w.bit(rol == Rol::Entrada);     // long_term_reference_flag
    } else {
        w.bit(0); // adaptive_ref_pic_marking_mode_flag: ventana deslizante
    }
    w.se(qp);
    if (pps_.deblockingControl) {
        w.ue(desbloqueo);
        if (desbloqueo != 1) {
            w.se(alfa);
            w.se(beta);
        }
    }
    Lector resto(rbsp);
    for (std::size_t b = 0; b < desde; ++b) resto.bit();
    for (std::size_t b = desde; b < hasta; ++b) w.bit(resto.bit());
    w.cola();
    nuevo = escapar(w.datos());
    if (!idr && (nuevo.size() < 2 || (nuevo[1] & 0xE0) != 0xE0)) {
        error = "cabecera de P con otra forma";
        return false;
    }
    return true;
}

bool Normalizador::normalizar(const std::uint8_t* au, std::size_t n, Rol rol, int idrId, std::vector<std::uint8_t>& out,
                              std::string& error) {
    out.clear();
    std::vector<std::uint8_t> sliceNuevo;
    int slices = 0;
    for (const auto& nal : partirAnnexB(au, n)) {
        if (nal.empty()) continue;
        const int tipo = nal[0] & 0x1f;
        const std::vector<std::uint8_t> rbsp = desescapar(nal.data(), nal.size());
        if (tipo == 7) {
            if (!leerSps(rbsp, spsNuevo_, error)) return false;
        } else if (tipo == 8) {
            // Todas las entradas con el mismo PPS que los P del loop (el QP inicial, el
            // filtro…): si no, los P que siguen a una entrada se leerían mal.
            if (hayPps_ && nal != ppsNal_) {
                error = "el PPS cambió entre una entrada y otra";
                return false;
            }
            if (!leerPps(rbsp, error)) return false;
            ppsNal_ = nal;
        } else if (tipo == 1 || tipo == 5) {
            if (!haySps_ || !hayPps_) {
                error = "slice antes del SPS/PPS";
                return false;
            }
            if (++slices > 1) {
                error = "más de un slice por cuadro (no soportado)";
                return false;
            }
            if (!slice(rbsp, rol, idrId, sliceNuevo, error)) return false;
        }
        // SEI (6), delimitador (9) y lo demás: fuera.
    }
    if (slices == 0) {
        error = "cuadro sin slices";
        return false;
    }
    if (rol != Rol::P) {
        conInicio(out, spsNuevo_);
        conInicio(out, ppsNal_);
    }
    conInicio(out, sliceNuevo);
    return true;
}

std::vector<std::uint8_t> Normalizador::costura() const {
    Escritor w;
    w.u(8, 0x21); // nal_ref_idc 1, slice no IDR
    w.ue(0);      // first_mb_in_slice
    w.ue(0);      // P
    w.ue(0);      // pps
    w.u(kLog2MaxFrameNum, 0);
    w.bit(0);     // num_ref_idx_active_override_flag (1 referencia activa)
    w.bit(1);     // ref_pic_list_modification_flag_l0
    w.ue(2);      //   modification_of_pic_nums_idc 2: de largo plazo
    w.ue(0);      //   long_term_pic_num 0 (el IDR de entrada)
    w.ue(3);      //   fin
    w.bit(0);     // adaptive_ref_pic_marking_mode_flag
    w.se(0);      // slice_qp_delta
    if (pps_.deblockingControl) w.ue(1); // disable_deblocking_filter_idc 1: sin filtro (copia exacta)
    w.ue(static_cast<std::uint32_t>(macrobloques())); // mb_skip_run: todos
    w.cola();
    std::vector<std::uint8_t> out;
    conInicio(out, escapar(w.datos()));
    return out;
}

bool ponerFrameNum(std::uint8_t* c, std::size_t n, int frameNum) {
    bool alguno = false;
    for (std::size_t i = 0; i + 6 <= n; ++i) {
        if (!(c[i] == 0 && c[i + 1] == 0 && c[i + 2] == 0 && c[i + 3] == 1)) continue;
        const std::uint8_t tipo = c[i + 4] & 0x1f;
        if (tipo != 1) return false;
        if ((c[i + 5] & 0xE0) != 0xE0) return false;
        c[i + 5] = static_cast<std::uint8_t>((c[i + 5] & 0xE1) | ((frameNum & 15) << 1));
        alguno = true;
        i += 5;
    }
    return alguno;
}

} // namespace hinchada::h264
