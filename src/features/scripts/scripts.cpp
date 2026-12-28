#include "scripts.h"
#include "script_cache.h"
namespace scripts {
Setting settings[]{{IDC_SCRIPTS,L"Scripts",{{"scripts",&Scripts<0>::on},{"scripts",&Scripts<1>::on}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings};
}
