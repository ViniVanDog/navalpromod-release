// Game data loaders: unit tests.
#include "../economy.h"
#include "../upgrades.h"
#include "../xml.h"
#include "support.h"

#include <cstdlib>

using namespace promod;
using promod::test::TempDir;

TEST_CASE("xml: elements, attributes, text and entities like ElementTree") {
    const auto root = xml::parse(
        "\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n<!-- c -->\r\n"
        "<ShipPreset Name=\"A &amp; B\" Template='Diana'>\r\n  <Modules>\r\n    <Pair>\r\n"
        "      <Key> STRUCTURE </Key>\r\n      <Value Template=\"Diana Hull\" CurrentHp=\"180\" />\r\n"
        "    </Pair>\r\n    <Pair><Key>X</Key><Value><Value>a/b/UniversalUniversalHull.prefab</Value></Value></Pair>\r\n"
        "  </Modules>\r\n  <Empty/>\r\n  <T>&lt;&#65;&#x42;<![CDATA[<c>]]></T>\r\n</ShipPreset>\r\n");
    CHECK(root->tag == "ShipPreset");
    CHECK(root->get("Name") == "A & B");
    CHECK(root->get("Template") == "Diana");
    CHECK(root->get("Missing", "x") == "x");
    CHECK(root->iter("Pair").size() == 2);
    CHECK(root->findall("Modules/Pair/Value").size() == 2);
    CHECK(root->findtext("Modules/Pair/Key") == std::optional<std::string>(" STRUCTURE "));
    CHECK(root->findtext("Empty") == std::optional<std::string>(""));
    CHECK_FALSE(root->findtext("Nothing").has_value());
    CHECK(root->findtext("T") == std::optional<std::string>("<AB<c>"));
    CHECK(root->iter("Pair")[1]->findtext("Value/Value") == std::optional<std::string>("a/b/UniversalUniversalHull.prefab"));
    CHECK_THROWS_AS(xml::parse("<a><b></a>"), PromodError);
    CHECK_THROWS_AS(xml::parse("<a x='1' x='2'/>"), PromodError);
    CHECK_THROWS_AS(xml::parse("<a>&nope;</a>"), PromodError);
    CHECK_THROWS_AS(xml::parse("<a/><b/>"), PromodError);
    CHECK_THROWS_AS(xml::parse_file("/nonexistent/x.xml"), xml::FileMissing);
}

TEST_CASE("economy: sized upgrade names") {
    CHECK(sized_name("Bow figure  -  Gazelle - S") == std::make_pair(std::string("Bow figure - Gazelle"), 'S'));
    CHECK(sized_name("Copper plating - L  ") == std::make_pair(std::string("Copper plating"), 'L'));
    CHECK(sized_name("Rig-M") == std::make_pair(std::string("Rig"), 'M'));
    CHECK_FALSE(sized_name("Copper plating").has_value());
    CHECK(sized_name("- S") == std::make_pair(std::string(), 'S'));  // as Python's regex: empty base
    CHECK(sized_name("A - - S") == std::make_pair(std::string("A -"), 'S'));
    CHECK_FALSE(sized_name("Plating - X").has_value());
}

TEST_CASE("economy: Python int() and float() on game values") {
    CHECK(py_int(json(3.9)) == 3);
    CHECK(py_int(json(-3.9)) == -3);
    CHECK(py_int(json(" 7 ")) == 7);
    CHECK(py_int(json(true)) == 1);
    CHECK_THROWS_AS(py_int(json(nullptr)), PromodError);
    CHECK_THROWS_AS(py_int(json("3.0")), PromodError);
    CHECK(py_float(json("2.5")) == 2.5);
    CHECK(py_float(json(4)) == 4.0);
    CHECK_FALSE(truthy(json(0)));
    CHECK_FALSE(truthy(json::array()));
    CHECK(truthy(json("0")));
}
