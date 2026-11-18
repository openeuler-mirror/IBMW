# Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

from pathlib import Path

from setuptools import find_packages, setup

package_name = 'ibmw_cli'
project_root = Path(__file__).resolve().parents[3]
version = (project_root / 'VERSION').read_text(encoding='utf-8').strip()

setup(
    name=package_name,
    version=version,
    packages=find_packages(exclude=['test']),
    install_requires=[
        'PyYAML>=5.4.1',
        'Jinja2>=3.0.3',
    ],
    # Not needed to run ibmw_cli: 'build' packs the standalone binary and
    # 'format' is used by the generated workspace format.sh. Pin versions
    # with `pip install -c constraints.txt`.
    extras_require={
        'build': ['pyinstaller>=6.1.0'],
        'format': ['autopep8>=1.6.0'],
    },
    author='IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame',
    author_email='fanglinxu@huawei.com',
    description='IB Middleware application python tools',
    license='Apache-2.0',
    entry_points={
        'console_scripts': [
            'ibmw_cli = ibmw_cli.main:main',
        ],
    },
    package_data={
        'ibmw_cli': [
            'templates/**/*',
            'templates/**/**/*',
        ],
    },
    include_package_data=True,
)
