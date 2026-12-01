/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__FONT__H__
#define __SGCT__FONT__H__

#ifdef SGCT_HAS_TEXT

#include <sgct/sgctexports.h>

#include <sgct/glm.h>
#include <unordered_map>

// Forward declarations of the FreeType types, which have to match FreeType's definitions
struct FT_LibraryRec_;
struct FT_GlyphRec_;
struct FT_FaceRec_;
using FT_Library = FT_LibraryRec_*;
using FT_Glyph = FT_GlyphRec_*;
using FT_Face = FT_FaceRec_*;
using FT_Fixed = signed long;

namespace sgct::text {

/**
 * Will handle font textures and rendering. Implementation is based on
 * <a href="http://nehe.gamedev.net/tutorial/freetype_fonts_in_opengl/24001/">Nehe's font
 * tutorial for freetype</a>.
 */
class SGCT_EXPORT Font {
public:
    struct FontFaceData {
        unsigned int texId = 0;
        float distToNextChar = 0.f;
        glm::vec2 pos = glm::vec2(0.f, 0.f);
        glm::vec2 size = glm::vec2(0.f, 0.f);
        FT_Glyph glyph = nullptr;
    };

    /**
     * Initializes all variables needed for the font. Needs to be called before creating
     * any textures for the font.
     *
     * \param face The truetype face pointer
     * \param height Font height in pixels
     */
    Font(FT_Library lib, FT_Face face, unsigned int height);

    /**
     * Cleans up memory used by the Font and destroys the OpenGL objects.
     */
    ~Font();

    /**
     * Get the font face data.
     */
    const Font::FontFaceData& fontFaceData(char c);

    /**
     * Get the vertex array id.
     */
    unsigned int vao() const;

    /**
     * Get height of the font.
     */
    float height() const;

    /**
     * Set the stroke (border) size.
     *
     * \param size The stroke size in pixels
     */
    void setStrokeSize(int size);

private:
    void createCharacter(char c);

    const FT_Library _library;
    const FT_Face _face;
    FT_Fixed _strokeSize = 1;
    const float _height;
    std::unordered_map<char, FontFaceData> _fontFaceData;
    unsigned int _vao = 0;
    unsigned int _vbo = 0;
};

} // namespace sgct

#endif // SGCT_HAS_TEXT
#endif // __SGCT__FONT__H__
