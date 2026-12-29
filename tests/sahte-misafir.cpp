// Derleme sunucusunda Misafir Gardi'nin yerine geçer: duyduğu her satırı yanındaki duyduklari.txt'ye yazar, "gel" denince
// geldiğini, "don" denince gittiğini söyler; yanında gotur.txt varsa içindekileri göndertir; girişi kapanınca kapanır.
#include <fstream>
#include <iostream>
#include <string>

#include <windows.h>

int main()
{
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring log(self);
    log = log.substr(0, log.rfind(L'\\') + 1) + L"duyduklari.txt";
    std::ofstream out(log.c_str(), std::ios::binary | std::ios::app);
    std::cout << "{\"op\":\"hazir\"}" << std::endl;
    if (std::ifstream items((log.substr(0, log.rfind(L'\\') + 1) + L"gotur.txt").c_str()); items) { // üstüne bırakılmış gibi
        for (std::string path; std::getline(items, path);)
            std::cout << "!yol " << path << std::endl;
        std::cout << "!gonder" << std::endl;
    }
    for (std::string line; std::getline(std::cin, line);) {
        out << line << std::endl;
        if (line.find("\"gel\"") != std::string::npos)
            std::cout << "{\"op\":\"geldim\"}" << std::endl;
        if (line.find("\"don\"") != std::string::npos)
            std::cout << "{\"op\":\"gitti\"}" << std::endl;
    }
    out << "kapandi" << std::endl;
}
