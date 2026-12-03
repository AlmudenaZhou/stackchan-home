import time
import os
from config.logger import setup_logging
from typing import Optional, Tuple, List
from core.providers.asr.dto.dto import InterfaceType
from core.providers.asr.base import ASRProviderBase

import requests

TAG = __name__
logger = setup_logging()

# parche homelab: frases que Whisper se inventa con ruido o silencio (se compara en minúsculas, por subcadena)
FRASES_FALSAS = [
    "suscríbete", "suscribete", "suscríbanse", "subtítulos realizados", "subtítulos por",
    "gracias por ver", "gracias por vernos", "amara.org",
    "thanks for watching", "thank you for watching", "subscribe to", "like and subscribe",
]


class ASRProvider(ASRProviderBase):
    def __init__(self, config: dict, delete_audio_file: bool):
        self.interface_type = InterfaceType.NON_STREAM
        self.api_key = config.get("api_key")
        self.api_url = config.get("base_url")
        self.model = config.get("model_name"); self.language = config.get("language")  # parche homelab
        self.guardar_wav = config.get("guardar_wav")  # parche homelab: pruebas STT
        self.vad_filter = config.get("vad_filter", True)  # parche homelab: quitar trozos sin voz
        self.frases_falsas = [f.lower() for f in config.get("frases_falsas", FRASES_FALSAS)]  # parche homelab
        self.output_dir = config.get("output_dir")
        self.delete_audio_file = delete_audio_file

        os.makedirs(self.output_dir, exist_ok=True)

    def requires_file(self) -> bool:
        return True

    async def speech_to_text(self, opus_data: List[bytes], session_id: str, artifacts=None) -> Tuple[Optional[str], Optional[str]]:
        file_path = None
        try:
            if artifacts is None:
                return "", None
            file_path = artifacts.file_path
                
            logger.bind(tag=TAG).info(f"file path: {file_path}")
            if self.guardar_wav:  # parche homelab: copia del WAV para pruebas de STT
                import shutil; os.makedirs("tmp/prueba-stt", exist_ok=True); shutil.copy(file_path, "tmp/prueba-stt/" + time.strftime("%H%M%S") + ".wav")
            headers = {
                "Authorization": f"Bearer {self.api_key}",
            }
            
            # 使用data参数传递模型名称
            data = {
                "model": self.model,
            **({"language": self.language} if self.language else {}),
            **({"vad_filter": "true"} if self.vad_filter else {}),  # parche homelab
            }


            with open(file_path, "rb") as audio_file:  # 使用with语句确保文件关闭
                files = {
                    "file": audio_file
                }

                start_time = time.time()
                response = requests.post(
                    self.api_url,
                    files=files,
                    data=data,
                    headers=headers
                )
                logger.bind(tag=TAG).debug(
                    f"语音识别耗时: {time.time() - start_time:.3f}s | 结果: {response.text}"
                )

            if response.status_code == 200:
                text = response.json().get("text", "")
                limpio = text.strip().lower()  # parche homelab: frases inventadas por Whisper
                if limpio and any(f in limpio for f in self.frases_falsas):
                    logger.bind(tag=TAG).info(f"parche homelab: frase inventada descartada: {text}")
                    text = ""
                return text, file_path
            else:
                raise Exception(f"API请求失败: {response.status_code} - {response.text}")
                
        except Exception as e:
            logger.bind(tag=TAG).error(f"语音识别失败: {e}")
            return "", None
        
