# Third-party software in the image

Made by `docker/third-party.sh` during the image build. mxl-fabrics-agent itself is MIT (`LICENSE`). In the image this file and the licence texts are in `/usr/share/doc/mxl-fabrics-agent/`; a text is named there relative to that directory.

| Name | Version | Licence | Source | Use | Text |
| --- | --- | --- | --- | --- | --- |
| MXL | 218ddaa0a08c12ffe75fc475ae65aa3d9eef16d7 | Apache-2.0 | https://github.com/dmf-mxl/mxl | shared library, changed by `docker/patches/` | `licenses/MXL.txt` |
| fmt | 12.2.1 | MIT | https://github.com/fmtlib/fmt | in libmxl | `licenses/fmt.txt` |
| spdlog | 1.17.0#1 | MIT | https://github.com/gabime/spdlog | in libmxl | `licenses/spdlog.txt` |
| stduuid | 1.2.3 | MIT | https://github.com/mariusbancila/stduuid | in libmxl | `licenses/stduuid.txt` |
| ms-gsl | 4.2.2 | MIT | https://github.com/microsoft/GSL | in libmxl | `licenses/ms-gsl.txt` |
| libuuid | 1.0.3#17 | BSD-3-Clause | https://sourceforge.net/projects/libuuid/ | in libmxl | `licenses/libuuid.txt` |
| picojson | 1.3.0 | BSD-2-Clause | https://github.com/kazuho/picojson | in the binary and in libmxl | `licenses/picojson.txt` |
| nmos-cpp | fe303849527394b03bdedc8f161f377fe458bb62 | Apache-2.0 | https://github.com/sony/nmos-cpp | in the binary, with the AMWA NMOS schemas (Apache-2.0) | `licenses/nmos-cpp.txt` |
| jwt-cpp | as in nmos-cpp | MIT | https://github.com/Thalhammer/jwt-cpp | in the binary | `licenses/jwt-cpp.txt` |
| nlohmann-json | 3.11.3 | MIT | https://github.com/nlohmann/json, https://github.com/pboettch/json-schema-validator | in the binary, with its schema validator | `licenses/nlohmann-json.txt` |
| websocketpp | 0.8.2-4 | BSD-3-Clause | https://github.com/zaphoyd/websocketpp | in the binary (headers) | `licenses/websocketpp.txt` |
| boost | 1.83.0-2.1ubuntu3.2 | BSL-1.0 | https://www.boost.org | in the binary (headers); its libraries are Ubuntu packages | `licenses/boost.txt` |
| libfabric | v2.3.1 | BSD-2-Clause or GPL-2.0-only (used under BSD-2-Clause) | https://github.com/ofiwg/libfabric | shared library | `licenses/libfabric.txt` |
| vue | 3.5.43 | MIT | https://github.com/vuejs/core | in the web UI | `licenses/vue.txt` |

The rest of the image are packages of Ubuntu 24.04. The agent links these of them: librdmacm and libibverbs (rdma-core, BSD or GPL-2.0, used under BSD), cpprestsdk (MIT), Boost (BSL-1.0), OpenSSL (Apache-2.0) and the libdnssd library of Avahi (LGPL-2.1-or-later). The base image also has separate programs under the GPL, for example bash and coreutils. Names and versions of all packages are in `ubuntu-packages.txt` next to this file in the image, their licence texts in `/usr/share/doc/<package>/copyright`, their sources at https://launchpad.net/ubuntu.
