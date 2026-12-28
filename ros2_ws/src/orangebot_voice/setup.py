from setuptools import setup

name = 'orangebot_voice'
setup(
    name=name,
    version='0.1.0',
    packages=[name],
    data_files=[
        ('share/ament_index/resource_index/packages', ['resource/' + name]),
        ('share/' + name, ['package.xml']),
        ('share/' + name + '/launch', ['launch/voice.launch.py']),
    ],
    install_requires=['setuptools'],
    zip_safe=True,
    maintainer='strNull',
    maintainer_email='24262805+strNull@users.noreply.github.com',
    description='Half-duplex OrangeBot voice nodes',
    license='Proprietary',
    entry_points={'console_scripts': [
        'audio = orangebot_voice.gateway:main',
        'asr = orangebot_voice.services:asr',
        'chat = orangebot_voice.services:chat',
        'tts = orangebot_voice.services:tts',
        'simulator = orangebot_voice.simulator:main',
    ]},
)
