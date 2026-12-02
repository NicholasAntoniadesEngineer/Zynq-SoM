#pragma once

namespace schgen::rules {

struct FieldExposure {
    bool source = false, sensitive = false;
};

bool fields_couple(const FieldExposure& one, const FieldExposure& other);

}
