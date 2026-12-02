/**
 * \file            main.cpp
 * \brief           Check installed C ABI linkage from a C++17 application.
 * \author          X-Gen-Lab
 */
#include <uff/app.h>
#include <uff/boot.h>
#include <uff/image.h>
#include <uff/protocol.h>
#include <uff/stage0.h>
#include <uff/update.h>

int main() {
    int order = 1;
    return uff_semver_compare("2.0.0+board.1", "2.0.0+board.2", &order) !=
               UFF_OK ||
           order != 0;
}
