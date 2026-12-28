# C++ API

Link `Falcon::download` and use the default factory. Pass a URL as the first argument.

```cpp
#include <falcon/download.hpp>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    auto engine = falcon::create_download_engine();
    if (!engine->is_url_supported(argv[1])) return 3;
    auto task = engine->add_task(argv[1]);
    if (!task || !engine->start_task(task->id())) return 4;
    task->wait();
    return task->status() == falcon::TaskStatus::Completed ? 0 : 1;
}
```

Use `find_package(FalconDownload CONFIG REQUIRED)` for the standalone package or `find_package(Falcon CONFIG REQUIRED)` for a full installation. A bare core engine needs explicit protocol registration.

[Core](./core) · [Protocols](./plugins) · [Events](./events) · [Low-level API](./low-level)
