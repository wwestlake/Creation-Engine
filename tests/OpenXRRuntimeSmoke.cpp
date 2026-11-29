#include <iostream>

#include "VR/OpenXRProvider.h"

int main()
{
    ce::vr::OpenXRProvider provider;
    if (!provider.initialize()) {
        const auto diagnostic=provider.diagnostic();
        std::cerr << provider.runtimeName() << " " << diagnostic << '\n';
        if (diagnostic.find("XR_ERROR_FORM_FACTOR_UNAVAILABLE")!=std::string::npos ||
            diagnostic.find("XR_ERROR_RUNTIME_UNAVAILABLE")!=std::string::npos) return 77;
        return 1;
    }

    std::cout << "OpenXR runtime ready; recommended eye target "
              << provider.recommendedRenderSize().width << 'x'
              << provider.recommendedRenderSize().height << "\n";
    provider.shutdown();
    return 0;
}
