#pragma once
#include <JuceHeader.h>
#include "GameUiDesktop.h"
#include "Render/Scene/Camera.h"

namespace ce::gameui
{
class PlaneRenderer final {
public:
    void draw(juce::OpenGLContext&,const Camera&,const std::vector<WorldPanel>&);
    void release();
    // Textures held for panels placed in the world. Screen panels (the HUD) are drawn by the same renderer but not counted.
    int worldTextures() const {
        return static_cast<int>(std::count_if(textures_.begin(),textures_.end(),[](const auto& item){return !item.second.screen;}));
    }
private:
    struct Texture {
        juce::Image source;
        juce::OpenGLTexture texture;
        bool screen{};
    };
    std::map<String,Texture> textures_;
    std::unique_ptr<juce::OpenGLShaderProgram> shader_;
    unsigned vao_{}, vertexBuffer_{};
    bool failed_{};
};
}
