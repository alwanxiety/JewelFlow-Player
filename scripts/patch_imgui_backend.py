"""Generate a JewelFlow-local patched copy of imgui_impl_opengl3.cpp.

The upstream file in FetchContent's build directory is never modified.
"""
from pathlib import Path
import sys


def replace_once(text: str, old: str, new: str, label: str) -> str:
    count = text.count(old)
    if count != 1:
        raise SystemExit(f"patch_imgui_backend: expected 1 match for {label}, got {count}")
    return text.replace(old, new, 1)


def main() -> int:
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    text = src.read_text(encoding="utf-8")

    text = replace_once(
        text,
        '#include "imgui_impl_opengl3.h"\n',
        '#define IMGUI_IMPL_OPENGL_LOADER_CUSTOM\n#include <glad/glad.h>\n#include "imgui_impl_opengl3.h"\n#include "ImGuiGLCounters.hpp"\n',
        "include",
    )
    text = replace_once(
        text,
        "    unsigned int    VboHandle, ElementsHandle;\n",
        "    unsigned int    VboHandle, ElementsHandle;\n    GLuint          VertexArrayObject;\n",
        "data VAO field",
    )
    text = replace_once(
        text,
        "    // Create buffers\n"
        "    glGenBuffers(1, &bd->VboHandle);\n"
        "    glGenBuffers(1, &bd->ElementsHandle);\n",
        "    // Create buffers\n"
        "    glGenBuffers(1, &bd->VboHandle);\n"
        "    glGenBuffers(1, &bd->ElementsHandle);\n"
        "#ifdef IMGUI_IMPL_OPENGL_USE_VERTEX_ARRAY\n"
        "    glGenVertexArrays(1, &bd->VertexArrayObject);\n"
        "#endif\n",
        "create VAO",
    )
    text = replace_once(
        text,
        "    if (bd->VboHandle)      { glDeleteBuffers(1, &bd->VboHandle); bd->VboHandle = 0; }\n"
        "    if (bd->ElementsHandle) { glDeleteBuffers(1, &bd->ElementsHandle); bd->ElementsHandle = 0; }\n",
        "    if (bd->VboHandle)      { glDeleteBuffers(1, &bd->VboHandle); bd->VboHandle = 0; }\n"
        "    if (bd->ElementsHandle) { glDeleteBuffers(1, &bd->ElementsHandle); bd->ElementsHandle = 0; }\n"
        "#ifdef IMGUI_IMPL_OPENGL_USE_VERTEX_ARRAY\n"
        "    if (bd->VertexArrayObject) { glDeleteVertexArrays(1, &bd->VertexArrayObject); bd->VertexArrayObject = 0; }\n"
        "#endif\n",
        "destroy VAO",
    )
    text = replace_once(
        text,
        "    // Avoid rendering when minimized, scale coordinates for retina displays (screen coordinates != framebuffer coordinates)\n"
        "    int fb_width = (int)(draw_data->DisplaySize.x * draw_data->FramebufferScale.x);\n",
        "    ImGuiGLCounters::last = {};\n"
        "    // Avoid rendering when minimized, scale coordinates for retina displays (screen coordinates != framebuffer coordinates)\n"
        "    int fb_width = (int)(draw_data->DisplaySize.x * draw_data->FramebufferScale.x);\n",
        "counter reset",
    )
    text = replace_once(
        text,
        "    // Setup desired GL state\n"
        "    // Recreate the VAO every time (this is to easily allow multiple GL contexts to be rendered to. VAO are not shared among GL contexts)\n"
        "    // The renderer would actually work without any VAO bound, but then our VertexAttrib calls would overwrite the default one currently bound.\n"
        "    GLuint vertex_array_object = 0;\n"
        "#ifdef IMGUI_IMPL_OPENGL_USE_VERTEX_ARRAY\n"
        "    GL_CALL(glGenVertexArrays(1, &vertex_array_object));\n"
        "#endif\n"
        "    ImGui_ImplOpenGL3_SetupRenderState(draw_data, fb_width, fb_height, vertex_array_object);\n",
        "    // Setup desired GL state\n"
        "    ImGui_ImplOpenGL3_SetupRenderState(draw_data, fb_width, fb_height, bd->VertexArrayObject);\n"
        "    ImGuiGLCountersStats gl_stats;\n"
        "    GLuint cached_texture = last_texture;\n"
        "    bool texture_cache_valid = true;\n",
        "reuse VAO",
    )
    text = replace_once(
        text,
        "                if (pcmd->UserCallback == ImDrawCallback_ResetRenderState)\n"
        "                    ImGui_ImplOpenGL3_SetupRenderState(draw_data, fb_width, fb_height, vertex_array_object);\n"
        "                else\n"
        "                    pcmd->UserCallback(cmd_list, pcmd);\n",
        "                if (pcmd->UserCallback == ImDrawCallback_ResetRenderState)\n"
        "                    ImGui_ImplOpenGL3_SetupRenderState(draw_data, fb_width, fb_height, bd->VertexArrayObject);\n"
        "                else\n"
        "                    pcmd->UserCallback(cmd_list, pcmd);\n"
        "                texture_cache_valid = false;\n",
        "reset state callback",
    )
    text = replace_once(
        text,
        "        else\n"
        "        {\n"
        "            GL_CALL(glBufferData(GL_ARRAY_BUFFER, vtx_buffer_size, (const GLvoid*)cmd_list->VtxBuffer.Data, GL_STREAM_DRAW));\n"
        "            GL_CALL(glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx_buffer_size, (const GLvoid*)cmd_list->IdxBuffer.Data, GL_STREAM_DRAW));\n"
        "        }\n",
        "        else\n"
        "        {\n"
        "            GL_CALL(glBufferData(GL_ARRAY_BUFFER, vtx_buffer_size, (const GLvoid*)cmd_list->VtxBuffer.Data, GL_STREAM_DRAW));\n"
        "            GL_CALL(glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx_buffer_size, (const GLvoid*)cmd_list->IdxBuffer.Data, GL_STREAM_DRAW));\n"
        "            gl_stats.bufferUploads += 2;\n"
        "        }\n",
        "buffer stats",
    )
    text = replace_once(
        text,
        "                // Bind texture, Draw\n"
        "                GL_CALL(glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)pcmd->GetTexID()));\n"
        "#ifdef IMGUI_IMPL_OPENGL_MAY_HAVE_VTX_OFFSET\n"
        "                if (bd->GlVersion >= 320)\n"
        "                    GL_CALL(glDrawElementsBaseVertex(GL_TRIANGLES, (GLsizei)pcmd->ElemCount, sizeof(ImDrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT, (void*)(intptr_t)(pcmd->IdxOffset * sizeof(ImDrawIdx)), (GLint)pcmd->VtxOffset));\n"
        "                else\n"
        "#endif\n"
        "                GL_CALL(glDrawElements(GL_TRIANGLES, (GLsizei)pcmd->ElemCount, sizeof(ImDrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT, (void*)(intptr_t)(pcmd->IdxOffset * sizeof(ImDrawIdx))));\n",
        "                // Bind texture only when it changed since the previous command/callback, then draw.\n"
        "                const GLuint cmd_texture = (GLuint)(intptr_t)pcmd->GetTexID();\n"
        "                if (!texture_cache_valid || cached_texture != cmd_texture)\n"
        "                {\n"
        "                    GL_CALL(glBindTexture(GL_TEXTURE_2D, cmd_texture));\n"
        "                    ++gl_stats.textureBinds;\n"
        "                    cached_texture = cmd_texture;\n"
        "                    texture_cache_valid = true;\n"
        "                }\n"
        "                else\n"
        "                {\n"
        "                    ++gl_stats.textureBindSkips;\n"
        "                }\n"
        "#ifdef IMGUI_IMPL_OPENGL_MAY_HAVE_VTX_OFFSET\n"
        "                if (bd->GlVersion >= 320)\n"
        "                    GL_CALL(glDrawElementsBaseVertex(GL_TRIANGLES, (GLsizei)pcmd->ElemCount, sizeof(ImDrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT, (void*)(intptr_t)(pcmd->IdxOffset * sizeof(ImDrawIdx)), (GLint)pcmd->VtxOffset));\n"
        "                else\n"
        "#endif\n"
        "                GL_CALL(glDrawElements(GL_TRIANGLES, (GLsizei)pcmd->ElemCount, sizeof(ImDrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT, (void*)(intptr_t)(pcmd->IdxOffset * sizeof(ImDrawIdx))));\n"
        "                ++gl_stats.drawCalls;\n"
        "                gl_stats.triangles += (unsigned)(pcmd->ElemCount / 3);\n",
        "texture bind cache and draw stats",
    )
    text = replace_once(
        text,
        "    // Destroy the temporary VAO\n"
        "#ifdef IMGUI_IMPL_OPENGL_USE_VERTEX_ARRAY\n"
        "    GL_CALL(glDeleteVertexArrays(1, &vertex_array_object));\n"
        "#endif\n"
        "\n",
        "",
        "remove per-frame VAO delete",
    )
    text = replace_once(
        text,
        "    if (last_program == 0 || glIsProgram(last_program)) glUseProgram(last_program);\n"
        "    glBindTexture(GL_TEXTURE_2D, last_texture);\n",
        "    if (last_program == 0 || glIsProgram(last_program)) glUseProgram(last_program);\n"
        "    if (!texture_cache_valid || cached_texture != last_texture)\n"
        "    {\n"
        "        glBindTexture(GL_TEXTURE_2D, last_texture);\n"
        "        ++gl_stats.textureBinds;\n"
        "    }\n"
        "    else\n"
        "    {\n"
        "        ++gl_stats.textureBindSkips;\n"
        "    }\n",
        "restore texture with cache",
    )
    text = replace_once(
        text,
        "    glViewport(last_viewport[0], last_viewport[1], (GLsizei)last_viewport[2], (GLsizei)last_viewport[3]);\n"
        "    glScissor(last_scissor_box[0], last_scissor_box[1], (GLsizei)last_scissor_box[2], (GLsizei)last_scissor_box[3]);\n"
        "    (void)bd; // Not all compilation paths use this\n",
        "    glViewport(last_viewport[0], last_viewport[1], (GLsizei)last_viewport[2], (GLsizei)last_viewport[3]);\n"
        "    glScissor(last_scissor_box[0], last_scissor_box[1], (GLsizei)last_scissor_box[2], (GLsizei)last_scissor_box[3]);\n"
        "    ImGuiGLCounters::last = gl_stats;\n"
        "    (void)bd; // Not all compilation paths use this\n",
        "publish stats",
    )
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(text, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
