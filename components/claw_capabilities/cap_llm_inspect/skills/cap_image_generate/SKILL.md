---
{
  "name": "cap_image_generate",
  "description": "How to generate an image from a text prompt with generate_image.",
  "metadata": {
    "cap_groups": [
      "cap_llm_inspect"
    ]
  }
}
---

# Image Generation

Use this skill when the user wants the device to create a new image from a text description.

## When to use
- The user asks to draw, generate, create, or render an image from a prompt.
- The result should be saved on the device for later viewing, sending, or inspection.

## Available capability
- `generate_image`: generate one image through the configured OpenAI-compatible Images API and save it under the device storage root.

## Calling rules
- Call `generate_image` directly.
- `prompt` is required and should describe the desired image clearly.
- `path` is optional. When omitted, the image is saved as `<storage_root>/generated.png`.
- The returned path is authoritative: the file extension may be adjusted to `.png`, `.jpg`, or `.webp` to match the bytes returned by the provider.
- To check the result, call `inspect_image` with the returned path.
- Image generation must be enabled and configured in the console under Image settings.

## Configuration
- `image_gen_enabled`: turns generation on.
- `image_gen_base_url`: OpenAI-compatible base URL, for example `https://api.siliconflow.cn/v1`.
- `image_gen_model`: provider image model.
- `image_gen_size`: requested size, for example `1024x1024`.

## Example
```json
{
  "prompt": "A cozy wooden cabin in a snowy forest at dusk, warm window light, wide shot",
  "path": "<storage_root>/generated.png"
}
```

## Notes
- Generation can take a while on slow networks. Do not retry immediately if the request is still running.
- The API key is configured in settings and is never accepted as a tool argument.
