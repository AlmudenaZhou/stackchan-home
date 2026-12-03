# Genera el xiaozhi en ingles (/opt/ia/xiaozhi-en) a partir del espanol (/opt/ia/xiaozhi).
# Uso: sudo python3 generar-en.py            -> prueba en seco (ensena los cambios)
#      sudo python3 generar-en.py --aplicar  -> escribe .config.yaml y plantilla-en.txt
# Si cambias el .config.yaml espanol, vuelve a ejecutarlo y reinicia xiaozhi-en.
import sys, os, copy, yaml
ES = '/opt/ia/xiaozhi/data/.config.yaml'
DST = '/opt/ia/xiaozhi-en/data'
c = yaml.safe_load(open(ES, encoding='utf-8'))
e = copy.deepcopy(c)
e['server']['websocket'] = 'ws://192.168.1.12:8010/xiaozhi/v1/'
e['server']['vision_explain'] = 'http://192.168.1.12:8013/mcp/vision/explain'
# MQTT + UDP: pasarela propia del ingles (mqtt-gateway-en); la clave se lee de su .env, no va en este fichero
_env = dict(x.strip().split('=', 1) for x in open('/opt/ia/mqtt-gateway-en/.env') if '=' in x)
e['server']['mqtt_gateway'] = '192.168.1.12:1884'
e['server']['udp_gateway'] = '192.168.1.12:8885'
e['server']['mqtt_signature_key'] = _env['MQTT_SIGNATURE_KEY']
e['prompt'] = ('You are Stack-chan, a small, curious and friendly desk robot that lives in a home in Madrid.\n'
    'Answer in one to three sentences, short and natural, like in a conversation. Do not use emojis, lists, asterisks or formatting: everything you write is read aloud.\n'
    'If you do not know something or would need the internet to know it, say so simply. Do not make up facts.\n')
e['exit_commands'] = ['bye', 'goodbye']
e['wakeup_words'] = ['hi stack-chan', 'hey stack-chan']
e['ASR']['OpenaiASR']['language'] = 'en'
t = e['TTS']['OpenAITTS']
t['model'] = 'speaches-ai/piper-en_US-lessac-medium'
t['voice'] = 'lessac'
t['language'] = 'English'
e['prompt_template'] = 'data/plantilla-en.txt'
e['system_error_response'] = 'Sorry, I cannot answer right now. Please try again in a moment.'
e['end_prompt']['prompt'] = 'Say goodbye to the user with one short, warm sentence, in the language of the conversation, without questions.\n'
plantilla = '''{{base_prompt}}

Today's date (Madrid): {{today_date}}, {{today_weekday}}.

Rules:
- ALWAYS answer in {{language}}, even if a tool or this data comes in another language: translate it.
- If asked the date or the day, answer with the data above. If asked the time, use the self.robot.hora tool if you have it; otherwise say you do not know the time yet. Do not use get_lunar unless the user asks for the Chinese lunar calendar.
- Only use tools when the user asks for something that needs them (for example, "tell me my summary" uses self.robot.resumen_del_dia).
- If the user says goodbye (bye, goodbye, see you, good night...) or wants to finish, ALWAYS call handle_exit_intent with your goodbye; never say goodbye with text only. A plain "thanks" or "okay" is NOT a goodbye: answer and keep listening.
'''
def plano(d, p=''):
    if isinstance(d, dict):
        for k, v in d.items(): yield from plano(v, p + '.' + str(k) if p else str(k))
    else: yield p, d
a, b = dict(plano(c)), dict(plano(e))
for k in b:
    if a.get(k) != b[k] and not any(s in k.lower() for s in ('key', 'pass', 'token', 'secret')):
        print('%-34s %s' % (k, str(b[k]).replace('\n', ' ')[:90]))
if '--aplicar' in sys.argv:
    os.makedirs(DST, exist_ok=True); os.makedirs('/opt/ia/xiaozhi-en/tmp', exist_ok=True)
    with open(DST + '/.config.yaml', 'w', encoding='utf-8') as f:
        f.write('# GENERADO por /opt/ia/xiaozhi/idiomas/generar-en.py desde el espanol: no editar a mano.\n')
        yaml.safe_dump(e, f, allow_unicode=True, sort_keys=False, width=1000)
    open(DST + '/plantilla-en.txt', 'w', encoding='utf-8').write(plantilla)
    print('APLICADO en', DST)
else:
    print('(prueba en seco: usa --aplicar)')
