# Implementation based on: https://conference.blender.org/2024/presentations/3843/

from typing import Optional
import mathutils
from bpy.props import StringProperty
import bpy
from bpy.types import Operator
from bpy_extras.io_utils import ImportHelper
import tomllib
from pathlib import Path
import numpy as np

bl_info = {
    "name": "PT Scene Import",
    "blender": (5, 00, 0), # This is the version I have, might work for previous versions as well
    "category": "Import-Export",
}

class SceneImportError(Exception):
    pass

class SceneCursor:
    def __init__(self, node):
        self.table = node

    def get_type(self):
        return self.table["type"]

    def get(self, name, default = None) -> any:
        return self.table[name] if default is None else self.table.get(name, default)

    def get_str(self, name, default: str | None = None) -> str:
        s = self.get(name, default)
        if not isinstance(s, str):
            raise SceneImportError(f"expected string for property '{name}'")
        return s

    def get_num(self, name, default: float | None = None) -> float:
        num = self.get(name, default)
        if not isinstance(num, int) and not isinstance(num, float):
            raise SceneImportError(f"expected number for property '{name}'")
        return float(num)

    def get_num_array(self, name, element_count: int, default: list[float] | None = None) -> np.typing.NDArray[np.float64]:
        array = self.table[name] if default is None else self.table.get(name, default)
        if not isinstance(array, list):
            raise SceneImportError(f"expected array for property '{name}'")
        if element_count == -1:
            return np.array(array)
        if len(array) != element_count:
            raise SceneImportError(f"array for property '{name}' should contain {element_count} values")
        return np.array(array, dtype=np.float64)

    def get_array(self, name) -> list:
        # TODO: maybe I could return a list of SceneCursor instead of a list of any
        array = self.get(name)
        if not isinstance(array, list):
            raise SceneImportError(f"expected array for property '{name}'")
        return array

    # can't use the standard type annotation directly here
    # as the class has not beed defined yet
    def get_element(self, name) -> "SceneCursor":
        return SceneCursor(self.table[name])

    def get_element_opt(self, name) -> Optional["SceneCursor"]:
        element = self.table.get(name)
        if element is None:
            return None
        return SceneCursor(element)

def color3_to_color4(color3: np.typing.NDArray[np.float64], alpha: float = 1.0) -> np.typing.NDArray[np.float64]:
    return np.array([color3[0], color3[1], color3[2], alpha])

class Importer:
    def __init__(self, path: Path):
        self.base_path = path.parent
        with open(path, "rb") as f:
            self.contents = SceneCursor(tomllib.load(f))

    def read_camera_transform(self, view_transform: SceneCursor):
        type = view_transform.get_type()
        match type:
            case "matrix":
                values = view_transform.get_num_array("matrix", 12).reshape((3, 4))
                values = np.vstack((values, [0, 0, 0, 1]))
                matrix = mathutils.Matrix(values)
                # the transform is view from world, we want world from view
                matrix.invert()
                l, r, _ = matrix.decompose()
                return l, r.to_euler()
            case "look_at":
                raise SceneImportError("look_at not supported yet")
                # position = view_transform.get_num_array("position", 3)
                # target = view_transform.get_num_array("target", 3)
                # up = view_transform.get_num_array("up", 3)
            case other:
                raise SceneImportError(f"view_transform '{other}' is not supported")

    def import_camera(self, options: SceneCursor):
        match options.get_type():
            case "perspective":
                loc, rot = self.read_camera_transform(options.get_element('view_transform'))
                print(loc, rot)
                fovy = options.get_num('fovy')
                bpy.ops.object.camera_add(location=loc, rotation=rot)
                camera = bpy.context.active_object
                # set fovy and specify that is the fov value we want to use.
                # - using sensor_fit = 'HORIZONTAL' it will use angle_x instead.
                # - using sensor_fit = 'AUTO' (default) it will use angle_y only
                # if image_width / image_height < 1
                camera.data.angle_y = np.deg2rad(fovy)
                camera.data.sensor_fit = 'VERTICAL'
            case other:
                raise SceneImportError(f"camera type '{other}' is not supported")

    def import_shape(self, element: SceneCursor):
        type = element.get_type()
        if type != "obj_mesh":
            print("WARNING: only 'obj_mesh' shapes are supported for the moment")
            return

        filename = element.get_str("filename")
        path = self.base_path / filename
        # blender uses z up, not sure about the y, but it works
        bpy.ops.wm.obj_import(filepath=str(path), forward_axis="Y", up_axis="Z")
        if len(bpy.context.selected_objects) != 1:
            print(f"WARNING: obj mesh at '{path}' contains multiple meshes")
        return bpy.context.active_object

    def import_material(self, primitive: SceneCursor):
        bsdf = primitive.get_element("bsdf")
        bsdf_type = bsdf.get_type()
        if bsdf_type != "diffuse":
            print("WARNING: only 'diffuse' bsdf are supported for now")
            return None

        material = bpy.data.materials.new("diffuse material")
        tree = material.node_tree
        # the material contains a principled bsdf by default
        tree.nodes.clear()
        out_node = tree.nodes.new("ShaderNodeOutputMaterial")

        diffuse_node = tree.nodes.new("ShaderNodeBsdfDiffuse")
        albedo = bsdf.get_num_array("albedo", 3)
        diffuse_node.inputs["Color"].default_value = color3_to_color4(albedo)
        diffuse_node.inputs["Roughness"].default_value = 0.0

        shader_output = diffuse_node.outputs["BSDF"]
        if (emitter := primitive.get_element_opt('emitter')) is not None:
            if (type := emitter.get_type()) != "area":
                print(f"WARNING: invalid emitter type '{type}' for shape")
                return
            radiance = emitter.get_num_array("radiance", 3)
            emitter_node = tree.nodes.new("ShaderNodeEmission")
            emitter_node.inputs["Color"].default_value = color3_to_color4(radiance)

            add_node = tree.nodes.new("ShaderNodeAddShader")
            tree.links.new(shader_output, add_node.inputs[0])
            tree.links.new(emitter_node.outputs["Emission"], add_node.inputs[1])
            shader_output = add_node.outputs[0]

        tree.links.new(shader_output, out_node.inputs["Surface"])
        return material

    def import_primitive(self, primitive: SceneCursor):
        type = primitive.get_type()
        if type != "object":
            print("WARNING: only 'object' primitives are supported for now")
            return

        shape = self.import_shape(primitive.get_element("shape"))
        if shape is None: return
        material = self.import_material(primitive)
        if material is None: return

        shape.data.materials.append(material)


    def import_all(self):
        scene = bpy.context.scene
        scene.render.resolution_x = int(self.contents.get_num('width'))
        scene.render.resolution_y = int(self.contents.get_num('height'))
        self.import_camera(self.contents.get_element("camera"))
        for prim in self.contents.get_array("primitive"):
            self.import_primitive(SceneCursor(prim))


class ImportScene(Operator, ImportHelper):
    bl_idname = "import_scene.toml"
    bl_label = "import PT scene"
    bl_options = {"REGISTER", "UNDO"}

    # pyrefly: ignore[invalid-annotation]
    filter_glob: StringProperty(default="*.toml")

    def draw(self, context: bpy.types.Context):
        # Draws the import panel ui
        sfile = context.space_data
        operator = sfile.active_operator
        self.layout.use_property_split = True
        self.layout.use_property_decorate = False
        # add properties as
        # self.layout.prop(operator, "prop")
        # where "prop" needs to be declared in the annotations
        # for example `prop: BoolProperty()`

    def execute(self, context):
        try:
            # filpath is from ImportHelper
            importer = Importer(Path(self.filepath))
            importer.import_all()
            return {"FINISHED"}
        except Exception as e:
            print(f"Unexpected exception occured while importing: {e}")
            self.report({"ERROR"}, str(e.args[0]))
            return {"CANCELLED"}

def menu_func_import(self, context):
    self.layout.operator(ImportScene.bl_idname, text="PT (.toml)")


def register():
    bpy.utils.register_class(ImportScene)
    bpy.types.TOPBAR_MT_file_import.append(menu_func_import)


def unregister():
    bpy.types.TOPBAR_MT_file_import.remove(menu_func_import)
    bpy.utils.unregister_class(ImportScene)


if __name__ == "__main__":
    register()
