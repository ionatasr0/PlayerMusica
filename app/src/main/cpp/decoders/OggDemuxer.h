// PlayerMusica — leitor de contêiner Ogg (RFC 3533), escrito do zero.
// Remonta pacotes de um fluxo lógico e oferece busca por granule (bisseção).
#pragma once
#include "../engine/Source.h"
#include <string>
#include <vector>

namespace pm {

class OggDemuxer {
public:
    bool open(Source* src, std::string* error);   // fixa o 1º fluxo lógico (BOS)

    struct Packet {
        std::vector<uint8_t> data;
        int64_t granule = -1;    // granule da página, se este pacote é o último terminado nela
        bool eos = false;        // última página do fluxo
    };
    // Próximo pacote do fluxo; false no fim.
    bool next(Packet& p);
    // Recomeça a leitura na primeira página que começa em offset >= pos.
    // Pacotes que continuam de páginas anteriores são descartados.
    void seekRaw(int64_t pos);
    // Granule da última página do fluxo (duração total), -1 se não achar.
    int64_t lastGranule();
    // Busca a última página com granule <= target (bisseção) e posiciona logo após ela.
    // Devolve o granule dessa página (ou -1 se a busca recomeçou do início dos dados).
    int64_t seekGranule(int64_t target, int64_t dataStart);
    // Offset da página que contém o início do próximo pacote (para lembrar onde o áudio começa).
    int64_t pageOffset() const { return pageStart_; }
    uint32_t serial() const { return serial_; }

private:
    struct Page {
        int64_t offset = 0, granule = -1;
        uint32_t serial = 0;
        int flags = 0, nseg = 0;
        uint8_t lacing[255];
        int64_t bodyLen = 0;
    };
    // Lê a página em `pos` (sem procurar sync). Verifica CRC.
    bool readPageAt(int64_t pos, Page& pg, std::vector<uint8_t>* body);
    // Procura a próxima página válida a partir de pos (até `limit`). -1 se não houver.
    int64_t findPage(int64_t pos, int64_t limit, Page& pg);
    bool loadNextPage();

    Source* src_ = nullptr;
    uint32_t serial_ = 0;
    int64_t size_ = 0;
    // página corrente
    Page page_;
    std::vector<uint8_t> body_;
    int seg_ = 0;              // próximo segmento a consumir
    size_t bodyPos_ = 0;
    int64_t nextPagePos_ = 0, pageStart_ = 0;
    std::vector<uint8_t> partial_;
    bool skipContinued_ = false, eof_ = false;
};

} // namespace pm
