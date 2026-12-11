// Header-only probe for the Drogon target reached without the config file
// (see apps/accountd/CMakeLists.txt). Includes only, so a green compile
// proves the discovered include dir belongs to a Drogon with the headers and
// sqlite3 dialect apps/accountd needs.

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpController.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/orm/DbClient.h>

namespace falcon::accountd::probe {

// References the ORM client type so the header must be real, not a stub.
using DbClientPtr = drogon::orm::DbClientPtr;

}  // namespace falcon::accountd::probe
