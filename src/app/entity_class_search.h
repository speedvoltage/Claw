#pragma once

#include <functional>

class QComboBox;

namespace pble
{
    void EnableEntityClassSearch( QComboBox &Box, std::function<void()> fnAccepted = {} );
    void ResolveEntityClassSearch( QComboBox &Box );
}
