#include <BootstrapForge/CLI/CompactInspectionResponse.hpp>

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace BootstrapForge::CLI
{
    namespace
    {
        using Json = nlohmann::ordered_json;
        constexpr std::array<const char*, 6> Columns{
            "index", "operation", "exitCode", "complete", "diagnostics", "result"};
        constexpr std::size_t MaximumPaths = 4096, MaximumSchemas = 256,
            MaximumKeys = 64, MaximumNodes = 250000, MaximumDepth = 32,
            MaximumDocumentBytes = 8u * 1024u * 1024u;
        struct Invalid {};
        void Require(bool ok) { if (!ok) throw Invalid{}; }
        bool Metadata(std::string_view key) { return key == "file" || key == "inspection"; }
        using Shape = std::vector<std::string>;
        Shape ObjectShape(const Json& object)
        {
            Require(object.is_object() && object.size() <= MaximumKeys && !object.empty());
            Shape shape;
            for (const auto& field : object.items())
            {
                Require(!field.key().empty() && field.key().size() <= 128);
                shape.push_back(field.key());
            }
            return shape;
        }
        struct Budget
        {
            std::size_t Nodes = 0;
            void Visit(std::size_t depth)
            {
                Require(depth <= MaximumDepth && ++Nodes <= MaximumNodes);
            }
        };
        struct Frequency
        {
            std::size_t Count = 0;
            std::optional<std::size_t> Index;
        };
        struct Encoder
        {
            std::map<std::string, Frequency> Paths;
            std::map<Shape, Frequency> Shapes;
            Json PathTable = Json::array(), Schemas = Json::array();
            Budget Limit;
            void Count(const Json& value, std::size_t depth = 0)
            {
                Limit.Visit(depth);
                if (value.is_object())
                    for (const auto& field : value.items())
                    {
                        const auto& child = field.value();
                        if (field.key() == "path")
                        {
                            Require(child.is_string() || child.is_null());
                            if (child.is_string())
                            {
                                const auto& path = child.get_ref<const std::string&>();
                                Require(path.size() <= 4096);
                                ++Paths[path].Count;
                                Require(Paths.size() <= MaximumPaths);
                            }
                        }
                        if (Metadata(field.key()))
                        {
                            Require(child.is_object() || child.is_null());
                            if (child.is_object())
                            {
                                ++Shapes[ObjectShape(child)].Count;
                                Require(Shapes.size() <= MaximumSchemas);
                            }
                        }
                        Count(child, depth + 1);
                    }
                else if (value.is_array())
                    for (const auto& child : value) Count(child, depth + 1);
            }
            Json Encode(const Json& value, std::size_t depth = 0)
            {
                Limit.Visit(depth);
                if (value.is_object())
                {
                    auto output = Json::object();
                    for (const auto& field : value.items())
                    {
                        const auto& key = field.key();
                        const auto& child = field.value();
                        if (key == "path" && child.is_string())
                        {
                            auto& frequency = Paths.at(child.get_ref<const std::string&>());
                            if (frequency.Count > 1)
                            {
                                if (!frequency.Index)
                                {
                                    frequency.Index = PathTable.size();
                                    PathTable.push_back(child);
                                }
                                output[key] = *frequency.Index;
                                continue;
                            }
                        }
                        if (Metadata(key) && child.is_object())
                        {
                            const auto shape = ObjectShape(child);
                            auto& frequency = Shapes.at(shape);
                            if (frequency.Count > 1)
                            {
                                if (!frequency.Index)
                                {
                                    frequency.Index = Schemas.size();
                                    Schemas.push_back(shape);
                                }
                                // Encode descendants normally, then strip
                                // only the keys represented by this schema.
                                const auto encoded = Encode(child, depth + 1);
                                auto tuple = Json::array({*frequency.Index});
                                for (const auto& name : shape) tuple.push_back(encoded.at(name));
                                output[key] = std::move(tuple);
                                continue;
                            }
                        }
                        output[key] = Encode(child, depth + 1);
                    }
                    return output;
                }
                if (value.is_array())
                {
                    auto output = Json::array();
                    for (const auto& child : value) output.push_back(Encode(child, depth+1));
                    return output;
                }
                return value;
            }
        };
        struct Decoder
        {
            const Json& Paths;
            const Json& Schemas;
            Budget Limit;
            std::vector<bool> UsedPaths, UsedSchemas;
            std::size_t ExpandedBytes = 0;
            void Charge(std::size_t bytes)
            {
                Require(bytes <= MaximumDocumentBytes - ExpandedBytes);
                ExpandedBytes += bytes;
            }
            Decoder(const Json& paths, const Json& schemas) : Paths(paths), Schemas(schemas)
            {
                Require(Paths.is_array() && Paths.size() <= MaximumPaths &&
                    Schemas.is_array() && Schemas.size() <= MaximumSchemas);
                std::set<std::string> uniquePaths;
                for (const auto& path : Paths)
                {
                    Require(path.is_string() && path.get_ref<const std::string&>().size() <= 4096);
                    Require(uniquePaths.insert(path.get<std::string>()).second);
                }
                std::set<Shape> uniqueShapes;
                for (const auto& schema : Schemas)
                {
                    Require(schema.is_array() && !schema.empty() && schema.size() <= MaximumKeys);
                    Shape shape;
                    std::set<std::string> names;
                    for (const auto& key : schema)
                    {
                        Require(key.is_string());
                        auto name = key.get<std::string>();
                        Require(!name.empty() && name.size() <= 128 && names.insert(name).second);
                        shape.push_back(std::move(name));
                    }
                    Require(uniqueShapes.insert(shape).second);
                }
                UsedPaths.resize(Paths.size());
                UsedSchemas.resize(Schemas.size());
            }
            static std::size_t Index(const Json& value, std::size_t count)
            {
                Require(value.is_number_unsigned() && value.get<std::uint64_t>() < count);
                return value.get<std::size_t>();
            }
            Json Field(std::string_view key, const Json& value, std::size_t depth)
            {
                Charge(key.size() + 3);
                if (key == "path")
                {
                    if (value.is_number_unsigned())
                    {
                        Limit.Visit(depth);
                        const auto index = Index(value, Paths.size());
                        UsedPaths[index] = true;
                        Charge(Paths.at(index).get_ref<const std::string&>().size() + 2);
                        return Paths.at(index);
                    }
                    Require(value.is_string() || value.is_null());
                }
                if (Metadata(key))
                {
                    if (value.is_array())
                    {
                        Limit.Visit(depth);
                        Require(!value.empty());
                        const auto index = Index(value[0], Schemas.size());
                        UsedSchemas[index] = true;
                        const auto& shape = Schemas.at(index);
                        Require(value.size() == shape.size() + 1);
                        Charge(2 + shape.size());
                        auto output = Json::object();
                        for (std::size_t i = 0; i < shape.size(); ++i)
                        {
                            const auto& name = shape[i].get_ref<const std::string&>();
                            output[name] = Field(name, value[i+1], depth+1);
                        }
                        return output;
                    }
                    Require(value.is_object() || value.is_null());
                }
                return Decode(value, depth);
            }
            Json Decode(const Json& value, std::size_t depth = 0)
            {
                Limit.Visit(depth);
                if (value.is_object() || value.is_array()) Charge(2 + value.size());
                else if (value.is_string()) Charge(value.get_ref<const std::string&>().size() + 2);
                else Charge(32);
                if (value.is_object())
                {
                    auto output = Json::object();
                    for (const auto& field : value.items())
                        output[field.key()] = Field(field.key(), field.value(), depth+1);
                    return output;
                }
                if (value.is_array())
                {
                    auto output = Json::array();
                    for (const auto& child : value) output.push_back(Decode(child, depth+1));
                    return output;
                }
                return value;
            }
        };
        // Bound parsed input before recursive serialization or copying.
        // Charge a lower bound on encoded bytes; the exact serialized
        // check below accounts for escaping and number formatting.
        void Preflight(const Json& value, Budget& budget, std::size_t& bytes,
            std::size_t depth = 0)
        {
            budget.Visit(depth);
            const auto charge = [&](std::size_t count) {
                Require(count <= MaximumDocumentBytes - bytes);
                bytes += count;
            };
            if (value.is_object() || value.is_array())
            {
                charge(2);
                for (const auto& field : value.items())
                {
                    if (value.is_object())
                    {
                        charge(field.key().size());
                        charge(3);
                    }
                    Preflight(field.value(), budget, bytes, depth + 1);
                }
            }
            else if (value.is_string())
            {
                charge(value.get_ref<const std::string&>().size());
                charge(2);
            }
            else charge(1);
        }
        std::size_t SerializedBytes(const Json& value)
        {
            Budget budget;
            std::size_t bytes = 0;
            Preflight(value, budget, bytes);
            return value.dump(-1, ' ', false, Json::error_handler_t::replace).size();
        }
        void ValidateOrdinaryRows(const Json& rows)
        {
            Require(rows.is_array() && rows.size() <= 16);
            std::size_t index = 0;
            for (const auto& row : rows)
            {
                Require(row.is_object() && row.size() == Columns.size());
                for (const auto* key : Columns) Require(row.contains(key));
                Require(row.at("index").is_number_unsigned() && row.at("index") == index++ &&
                    (row.at("operation").is_null() || row.at("operation").is_string()) &&
                    row.at("exitCode").is_number_integer() && row.at("complete").is_boolean() &&
                    row.at("diagnostics").is_array() && row.at("result").is_object());
            }
        }
    }

    nlohmann::ordered_json CompactMixedInspectionResponse(const Json& ordinary)
    {
        try
        {
            if (!ordinary.is_object() || ordinary.value("mixedFormat", "") != "mixed-inspection-v1" ||
                ordinary.contains("itemColumns") || ordinary.contains("pathTable") ||
                ordinary.contains("metadataSchemas")) return ordinary;
            const auto& rows = ordinary.at("items");
            Require(rows.is_array() && rows.size() <= 16 &&
                SerializedBytes(ordinary) <= MaximumDocumentBytes);
            Encoder encoder;
            for (const auto& row : rows)
            {
                Require(row.is_object() && row.size() == Columns.size());
                for (const auto* name : Columns) Require(row.contains(name));
                encoder.Count(row);
            }
            encoder.Limit = {};
            auto packed = Json::array();
            for (const auto& row : rows)
            {
                const auto encoded = encoder.Encode(row);
                auto tuple = Json::array();
                for (const auto* name : Columns) tuple.push_back(encoded.at(name));
                packed.push_back(std::move(tuple));
            }
            auto compact = ordinary;
            compact["mixedFormat"] = "mixed-inspection-compact-v1";
            compact["items"] = std::move(packed);
            compact["itemColumns"] = Columns;
            compact["pathTable"] = std::move(encoder.PathTable);
            compact["metadataSchemas"] = std::move(encoder.Schemas);
            if (SerializedBytes(compact) < SerializedBytes(ordinary))
            {
                // The bounded decoder must accept our own representation.
                // Do not publish a compact result that cannot round-trip.
                const auto expanded = ExpandMixedInspectionResponse(compact);
                if (expanded && *expanded == ordinary) return compact;
            }
        }
        catch (...) {} // optional representation; original evidence remains intact
        return ordinary;
    }

    std::optional<nlohmann::ordered_json> ExpandMixedInspectionResponse(const Json& compact)
    {
        try
        {
            Require(compact.is_object() && SerializedBytes(compact) <= MaximumDocumentBytes);
            const auto format = compact.at("mixedFormat").get<std::string>();
            if (format == "mixed-inspection-v1")
            {
                Require(!compact.contains("itemColumns") && !compact.contains("pathTable") &&
                    !compact.contains("metadataSchemas"));
                ValidateOrdinaryRows(compact.at("items"));
                return compact;
            }
            Require(format == "mixed-inspection-compact-v1" && compact.at("itemColumns") == Json(Columns));
            const auto& rows = compact.at("items");
            Require(rows.is_array() && rows.size() <= 16);
            Decoder decoder(compact.at("pathTable"), compact.at("metadataSchemas"));
            auto expanded = Json::array();
            for (const auto& tuple : rows)
            {
                Require(tuple.is_array() && tuple.size() == Columns.size());
                auto row = Json::object();
                for (std::size_t i = 0; i < Columns.size(); ++i)
                    row[Columns[i]] = decoder.Field(Columns[i], tuple[i], 1);
                Require(row.at("index").is_number_unsigned() && row.at("index") == expanded.size() &&
                    (row.at("operation").is_null() || row.at("operation").is_string()) &&
                    row.at("exitCode").is_number_integer() && row.at("complete").is_boolean() &&
                    row.at("diagnostics").is_array() && row.at("result").is_object());
                expanded.push_back(std::move(row));
            }
            for (bool used : decoder.UsedPaths) Require(used);
            for (bool used : decoder.UsedSchemas) Require(used);
            auto result = compact;
            result["mixedFormat"] = "mixed-inspection-v1";
            result["items"] = std::move(expanded);
            result.erase("itemColumns"); result.erase("pathTable"); result.erase("metadataSchemas");
            ValidateOrdinaryRows(result.at("items"));
            Require(SerializedBytes(result) <= MaximumDocumentBytes);
            return result;
        }
        catch (...) { return std::nullopt; }
    }
}
