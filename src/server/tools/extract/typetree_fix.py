"""Type-tree generator with fixes for TypeTreeGeneratorAPI's mistakes.

TypeTreeGeneratorAPI describes a `List<string>` / `string[]` field as a single
`string` node whose array holds strings instead of chars. Unity serialises it
as an array of strings, so every following field is read misaligned ("Negative
length read from TypeTree"). Found on `OpenWorldPorts.Port.CountyPorts` while
reading DesignDB.

It also leaves a serializable class empty when it meets the same class again
inside a nested array (DesignDB `FishingLootTableDesc.LootTableTemplates`
elements had no `TemplateReference` PPtr), which misaligns everything after
it. `fill_empty_classes` copies the fields from a filled node of that class.
"""

from UnityPy.helpers.TypeTreeGenerator import TypeTreeGenerator


def fix_string_lists(node) -> int:
    """Retype string nodes whose array elements are strings as vectors."""
    fixed = 0
    if node.m_Type == "string" and node.m_Children:
        array = node.m_Children[0]
        if len(array.m_Children) >= 2 and array.m_Children[1].m_Type == "string":
            node.m_Type = "vector"
            fixed += 1
    for child in node.m_Children:
        fixed += fix_string_lists(child)
    return fixed


PRIMITIVES = {"bool", "char", "SInt8", "UInt8", "SInt16", "UInt16", "short", "unsigned short",
              "int", "unsigned int", "SInt32", "UInt32", "SInt64", "UInt64", "long long",
              "unsigned long long", "float", "double", "string", "Array", "TypelessData"}


def _clone(node, level: int):
    return type(node)(
        m_Level=level, m_Type=node.m_Type, m_Name=node.m_Name, m_ByteSize=node.m_ByteSize,
        m_VariableCount=node.m_VariableCount, m_Index=node.m_Index, m_TypeFlags=node.m_TypeFlags,
        m_Version=node.m_Version, m_MetaFlag=node.m_MetaFlag,
        m_Children=[_clone(child, level + 1) for child in node.m_Children])


def fill_empty_classes(root) -> int:
    """Give empty class nodes the fields of a filled node of the same class."""
    filled = {}
    for node in root.traverse():
        if node.m_Children and node.m_Type not in PRIMITIVES and not node.m_Type.startswith("PPtr<"):
            filled.setdefault(node.m_Type, node)
    fixed = 0
    for node in list(root.traverse()):
        source = filled.get(node.m_Type)
        if not node.m_Children and source is not None and source is not node:
            node.m_Children = [_clone(child, node.m_Level + 1) for child in source.m_Children]
            fixed += 1
    return fixed


class FixedTypeTreeGenerator(TypeTreeGenerator):
    """Drop-in for UnityPy's generator that applies fix_string_lists."""

    def get_nodes_up(self, assembly: str, fullname: str):
        key = (assembly if assembly.endswith(".dll") else f"{assembly}.dll", fullname)
        cached = key in self.cache
        node = super().get_nodes_up(assembly, fullname)
        if not cached:
            fix_string_lists(node)
            fill_empty_classes(node)
        return node
