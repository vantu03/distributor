#include <distributor/distributor.hpp>
#include <cstdio>

int main() {
    distributor::sdk::Options o;
    o.install_root = "/nonexistent/path";
    auto [u, err] = distributor::sdk::Updater::open(o);
    if (!err || err.code != DISTRIBUTOR_E_NOT_INSTALLED) return 1;
    std::puts("installed cpp17 consumer ok");
    return 0;
}
