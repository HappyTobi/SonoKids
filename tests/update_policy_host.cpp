#include "sonokids/update_policy.hpp"
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using namespace sonokids;
using namespace sonokids::update_policy;

static void stream_tests() {
    std::string error;
    int reads = 0, writes = 0;
    bool ready = false;
    Stream stream{
        [&](uint8_t*, size_t) { ++reads; return reads == 1 ? 4 : 0; },
        [&]() { return ready; },
        [&](const uint8_t*, size_t) { ++writes; return true; }};
    assert(!copy_image(4, stream, error) && !reads && !writes);

    ready = true;
    stream.read = [&](uint8_t*, size_t) { ++reads; ready = false; return 4; };
    assert(!copy_image(4, stream, error) && writes == 0);

    ready = true;
    reads = writes = 0;
    stream.read = [&](uint8_t*, size_t) { return ++reads == 1 ? 4 : -1; };
    assert(!copy_image(8, stream, error) && writes == 1);
    reads = writes = 0;
    stream.read = [&](uint8_t*, size_t) { return ++reads == 1 ? 4 : 0; };
    assert(!copy_image(8, stream, error) && writes == 1);
    reads = writes = 0;
    assert(!copy_image(3, stream, error) && writes == 0);
    reads = writes = 0;
    assert(copy_image(4, stream, error) && writes == 1);

    reads = writes = 0;
    stream.write = [&](const uint8_t*, size_t) { ++writes; ready = false; return true; };
    assert(!copy_image(4, stream, error) && writes == 1);
    ready = true;
    reads = writes = 0;
    stream.write = [&](const uint8_t*, size_t) { ++writes; return false; };
    assert(!copy_image(4, stream, error) && writes == 1);

    Status status;
    assert(!idle(status));
    status.known_idle = true;
    assert(!idle(status)); // Unknown/disconnected must not become false idle.
    status.connected = true;
    assert(idle(status));
    status.mutation_pending = true;
    assert(!idle(status));
    status.mutation_pending = false;
    status.playing = true;
    assert(!idle(status));
}

static void identity_tests() {
    const char version[] = "1.2.3";
    const char project[] = "sonokids";
    assert(image_identity(version, sizeof(version), project, sizeof(project), "1.2.3"));
    assert(!image_identity(version, sizeof(version), project, sizeof(project), "1.2.4"));
    const char other[] = "other-project";
    assert(!image_identity(version, sizeof(version), other, sizeof(other), "1.2.3"));
    const char prefix[] = "sonokids-other";
    assert(!image_identity(version, sizeof(version), prefix, sizeof(prefix), "1.2.3"));
    assert(!image_identity(version, sizeof(version) - 1, project, sizeof(project), "1.2.3"));
    assert(!image_identity(version, sizeof(version), project, sizeof(project) - 1, "1.2.3"));
}

int main(int argc, char** argv) {
    Config default_config;
    assert(release_repo(default_config) == "HappyTobi/SonoKids");
    default_config.release_repo = "example/fork";
    assert(release_repo(default_config) == "example/fork");
    if (argc == 2 && std::string(argv[1]) == "--identity-tests") {
        identity_tests();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--stream-tests") {
        stream_tests();
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--url")
        return allowed_https_url(argv[2]) ? 0 : 1;
    if (argc == 3 && std::string(argv[1]) == "--repo")
        return valid_repo(argv[2]) ? 0 : 1;
    if (argc != 4 && argc != 5) return 2;
    std::ifstream file(argv[1], std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Manifest manifest;
    std::string error;
    if (!parse_manifest(bytes, argv[2], std::stoull(argv[3]), manifest, error, argc == 5)) {
        std::cerr << error;
        return 1;
    }
    std::cout << manifest.version << " " << manifest.size << " " << manifest.asset;
}
