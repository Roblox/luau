// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details

#include "SubtypingPropertyFixture.h"

namespace Luau
{

SubtypingPropertyFixture::SubtypingPropertyFixture()
{
    iceReporter_.onInternalError = [](const char* message) {
        throw InternalCompilerError{message};
    };
}

}
